#include "cpptools_codegen/projectedits.h"

#include "cpptools_codegen/classbody.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

namespace cpptools_codegen {

namespace {

bool identChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

std::string trimmed(const std::string& s) {
    std::size_t a = 0;
    std::size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])) != 0) {
        ++a;
    }
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])) != 0) {
        --b;
    }
    return s.substr(a, b - a);
}

std::string fileName(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string where(const NameSite& site) {
    return fileName(site.file) + ":" + std::to_string(site.line);
}

// Where the name starts at a site: the offset itself, or past a destructor's '~'; npos when the text isn't `name` there
// as a whole word.
std::size_t nameAt(const std::string& text, std::size_t offset, const std::string& name) {
    std::size_t at = offset;
    if (at < text.size() && text[at] == '~') {
        ++at;
    }
    if (at + name.size() > text.size() || text.compare(at, name.size(), name) != 0) {
        return std::string::npos;
    }
    if ((at > 0 && identChar(text[at - 1])) || (at + name.size() < text.size() && identChar(text[at + name.size()]))) {
        return std::string::npos;
    }
    return at;
}

struct Change {
    std::size_t offset = 0;
    std::size_t length = 0;
    std::string text;
};

// The sites by file, each once, in order.
std::map<std::string, std::vector<NameSite>> byFile(const std::vector<NameSite>& sites) {
    std::map<std::string, std::vector<NameSite>> out;
    std::set<std::pair<std::string, std::size_t>> seen;
    for (const NameSite& s : sites) {
        if (seen.insert({ s.file, s.offset }).second) {
            out[s.file].push_back(s);
        }
    }
    for (auto& entry : out) {
        std::sort(entry.second.begin(), entry.second.end(), [](const NameSite& a, const NameSite& b) { return a.offset < b.offset; });
    }
    return out;
}

std::string applied(const std::string& text, std::vector<Change> changes) {
    std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) { return a.offset < b.offset; });
    std::string out;
    std::size_t at = 0;
    for (const Change& c : changes) {
        if (c.offset < at) {
            continue;   // overlapping: the first wins
        }
        out.append(text, at, c.offset - at);
        out += c.text;
        at = c.offset + c.length;
    }
    out.append(text, at, std::string::npos);
    return out;
}

// What can't be reached at a site in a macro: "inside macro DRAW_ALL, geo.h:40".
std::string macroReason(const std::string& text, const NameSite& site) {
    const std::string macro = macroAt(text, site.offset);
    return (macro.empty() ? std::string("inside a macro") : "inside macro " + macro) + ", " + where(site);
}

void skipSpace(const std::string& text, std::size_t& at) {
    while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])) != 0) {
        ++at;
    }
}

// The ')' matching the '(' at `open`, skipping strings, chars and comments; npos when unmatched.
std::size_t matchingParen(const std::string& text, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"' || c == '\'') {
            for (++i; i < text.size() && text[i] != c; ++i) {
                if (text[i] == '\\') {
                    ++i;
                }
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            i = text.find('\n', i);
            if (i == std::string::npos) {
                return std::string::npos;
            }
            continue;
        }
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            i = text.find("*/", i + 2);
            if (i == std::string::npos) {
                return std::string::npos;
            }
            ++i;
            continue;
        }
        if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            --depth;
            if (depth == 0) {
                return c == ')' ? i : std::string::npos;
            }
        }
    }
    return std::string::npos;
}

}  // namespace

std::string identifierProblem(const std::string& name) {
    static const std::set<std::string> keywords = {
        "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break", "case", "catch", "char",
        "char8_t", "char16_t", "char32_t", "class", "compl", "concept", "const", "consteval", "constexpr", "constinit",
        "const_cast", "continue", "co_await", "co_return", "co_yield", "decltype", "default", "delete", "do", "double",
        "dynamic_cast", "else", "enum", "explicit", "export", "extern", "false", "float", "for", "friend", "goto", "if",
        "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or",
        "or_eq", "private", "protected", "public", "register", "reinterpret_cast", "requires", "return", "short",
        "signed", "sizeof", "static", "static_assert", "static_cast", "struct", "switch", "template", "this",
        "thread_local", "throw", "true", "try", "typedef", "typeid", "typename", "union", "unsigned", "using", "virtual",
        "void", "volatile", "wchar_t", "while", "xor", "xor_eq" };
    if (name.empty()) {
        return "a name can't be empty";
    }
    if (std::isdigit(static_cast<unsigned char>(name[0])) != 0) {
        return "a name can't start with a digit";
    }
    for (char c : name) {
        if (!identChar(c)) {
            return std::string("'") + c + "' can't be in a name";
        }
    }
    if (keywords.count(name) != 0) {
        return "'" + name + "' is a C++ keyword";
    }
    return std::string();
}

std::vector<Unreached> uncoveredUses(const FileTexts& texts, const std::vector<std::string>& files, const std::vector<NameSite>& sites,
                                     const std::string& name) {
    std::set<std::pair<std::string, std::size_t>> covered;
    std::set<std::string> macros;   // already reported through a site in them
    for (const NameSite& site : sites) {
        covered.insert({ site.file, site.offset });
        const auto text = texts.find(site.file);
        if (site.inMacro && text != texts.end()) {
            macros.insert(macroAt(text->second, site.offset));
        }
    }
    std::vector<Unreached> out;
    std::set<std::string> seen;
    for (const std::string& file : files) {
        const auto found = texts.find(file);
        if (found == texts.end() || !seen.insert(file).second) {
            continue;
        }
        const std::string& text = found->second;
        auto report = [&](std::size_t offset, std::size_t line, const std::string& how) {
            std::size_t lineStart = offset;
            while (lineStart > 0 && text[lineStart - 1] != '\n') {
                --lineStart;
            }
            Unreached u;
            u.file = file;
            u.line = line;
            u.column = offset - lineStart + 1;
            u.message = "may use '" + name + "' (" + how + "): " + fileName(file) + ":" + std::to_string(line);
            out.push_back(std::move(u));
        };
        for (const SourceToken& token : tokenizeCpp(text)) {
            if (token.kind == SourceToken::Kind::Identifier) {
                if (token.end - token.begin == name.size() && text.compare(token.begin, name.size(), name) == 0 &&
                    covered.count({ file, token.begin }) == 0) {
                    report(token.begin, token.line, "in a template?");
                }
                continue;
            }
            if (token.kind != SourceToken::Kind::Directive) {
                continue;
            }
            // In a directive: a #define's body.
            const std::string macro = macroAt(text, token.begin);
            if (macro.empty() || macros.count(macro) != 0) {
                continue;
            }
            std::size_t line = token.line;
            for (std::size_t at = token.begin; at < token.end; ++at) {
                if (text[at] == '\n') {
                    ++line;
                    continue;
                }
                const bool start = at == token.begin || !identChar(text[at - 1]);
                if (start && text.compare(at, name.size(), name) == 0 && at + name.size() <= token.end &&
                    (at + name.size() == text.size() || !identChar(text[at + name.size()])) && covered.count({ file, at }) == 0) {
                    report(at, line, "in macro " + macro);
                }
            }
        }
    }
    return out;
}

std::string macroAt(const std::string& text, std::size_t offset) {
    // The logical line holding `offset`: back over lines that end with a continuation.
    std::size_t start = offset;
    while (start > 0 && text[start - 1] != '\n') {
        --start;
    }
    while (start > 0) {
        std::size_t end = start - 1;   // the previous line's '\n'
        while (end > 0 && text[end - 1] == '\r') {
            --end;
        }
        if (end == 0 || text[end - 1] != '\\') {
            break;
        }
        start = end - 1;
        while (start > 0 && text[start - 1] != '\n') {
            --start;
        }
    }
    std::size_t at = start;
    skipSpace(text, at);
    if (at < text.size() && text[at] == '#') {
        ++at;
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t')) {
            ++at;
        }
        if (text.compare(at, 6, "define") == 0) {
            at += 6;
            skipSpace(text, at);
            const std::size_t begin = at;
            while (at < text.size() && identChar(text[at])) {
                ++at;
            }
            return text.substr(begin, at - begin);
        }
    }
    // A macro's use: the identifier there.
    std::size_t end = offset;
    while (end < text.size() && identChar(text[end])) {
        ++end;
    }
    return offset < end ? text.substr(offset, end - offset) : std::string();
}

ProjectEditResult planRename(const FileTexts& texts, const std::vector<NameSite>& sites, const std::string& oldName,
                             const std::string& newName) {
    ProjectEditResult result;
    const std::string problem = identifierProblem(newName);
    if (!problem.empty()) {
        result.error = problem;
        return result;
    }
    if (newName == oldName) {
        result.error = "the name is the same";
        return result;
    }
    for (const auto& entry : byFile(sites)) {
        const auto text = texts.find(entry.first);
        if (text == texts.end()) {
            for (const NameSite& s : entry.second) {
                result.unreached.push_back({ s.file, s.line, s.column, "not renamed: " + where(s) + " couldn't be read" });
            }
            continue;
        }
        std::vector<Change> changes;
        for (const NameSite& s : entry.second) {
            if (s.inMacro) {
                result.unreached.push_back({ s.file, s.line, s.column, "not renamed: " + macroReason(text->second, s) });
                continue;
            }
            const std::size_t at = nameAt(text->second, s.offset, oldName);
            if (at == std::string::npos) {
                result.unreached.push_back({ s.file, s.line, s.column, "not renamed: " + where(s) + " doesn't say '" + oldName + "' there now" });
                continue;
            }
            changes.push_back({ at, oldName.size(), newName });
        }
        if (!changes.empty()) {
            result.files.push_back({ entry.first, text->second, applied(text->second, changes) });
        }
    }
    result.ok = true;
    return result;
}

ProjectEditResult planMemberAccess(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                   bool toPointer) {
    ProjectEditResult result;
    for (const auto& entry : byFile(uses)) {
        const auto text = texts.find(entry.first);
        if (text == texts.end()) {
            continue;
        }
        const std::string& t = text->second;
        std::vector<Change> changes;
        for (const NameSite& s : entry.second) {
            if (s.inMacro) {
                result.unreached.push_back({ s.file, s.line, s.column, "not changed: " + macroReason(t, s) });
                continue;
            }
            const std::size_t at = nameAt(t, s.offset, name);
            if (at == std::string::npos) {
                continue;
            }
            std::size_t next = at + name.size();
            skipSpace(t, next);
            if (toPointer && next < t.size() && t[next] == '.' && (next + 1 >= t.size() || (t[next + 1] != '.' && t[next + 1] != '*' &&
                                                                                           std::isdigit(static_cast<unsigned char>(t[next + 1])) == 0))) {
                changes.push_back({ next, 1, "->" });
            } else if (!toPointer && t.compare(next, 2, "->") == 0 && (next + 2 >= t.size() || t[next + 2] != '*')) {
                changes.push_back({ next, 2, "." });
            }
        }
        if (!changes.empty()) {
            result.files.push_back({ entry.first, t, applied(t, changes) });
        }
    }
    result.ok = true;
    return result;
}

std::vector<std::string> splitArguments(const std::string& inside) {
    std::vector<std::string> out;
    if (trimmed(inside).empty()) {
        return out;
    }
    int depth = 0;
    int angle = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < inside.size(); ++i) {
        const char c = inside[i];
        if (c == '"' || c == '\'') {
            for (++i; i < inside.size() && inside[i] != c; ++i) {
                if (inside[i] == '\\') {
                    ++i;
                }
            }
            continue;
        }
        if (c == '(' || c == '[' || c == '{') {
            ++depth;
        } else if (c == ')' || c == ']' || c == '}') {
            --depth;
        } else if (c == '<' && i > 0 && (identChar(inside[i - 1]) || inside[i - 1] == '>') && inside.compare(i, 2, "<<") != 0 &&
                   inside.compare(i, 2, "<=") != 0) {
            // A template's argument list (`std::pair<int, int>`): `a < b, c > d` reads wrong, the compile check catches it.
            const std::size_t close = inside.find('>', i);
            const std::size_t comma = inside.find(',', i);
            if (close != std::string::npos && (comma == std::string::npos || comma < close)) {
                ++angle;
            }
        } else if (c == '>' && angle > 0 && inside.compare(i > 0 ? i - 1 : i, 2, "->") != 0) {
            --angle;
        } else if (c == ',' && depth == 0 && angle == 0) {
            out.push_back(trimmed(inside.substr(start, i - start)));
            start = i + 1;
        }
    }
    out.push_back(trimmed(inside.substr(start)));
    return out;
}

ProjectEditResult planCallSites(const FileTexts& texts, const std::vector<NameSite>& calls, const std::string& name,
                                const std::vector<CallArgument>& arguments) {
    ProjectEditResult result;
    for (const auto& entry : byFile(calls)) {
        const auto text = texts.find(entry.first);
        if (text == texts.end()) {
            continue;
        }
        const std::string& t = text->second;
        std::vector<Change> changes;
        for (const NameSite& s : entry.second) {
            if (s.inMacro) {
                result.unreached.push_back({ s.file, s.line, s.column, "call not changed: " + macroReason(t, s) });
                continue;
            }
            const std::size_t at = nameAt(t, s.offset, name);
            if (at == std::string::npos) {
                result.unreached.push_back({ s.file, s.line, s.column, "call not changed: " + where(s) + " doesn't say '" + name + "' there now" });
                continue;
            }
            std::size_t open = at + name.size();
            skipSpace(t, open);
            if (open >= t.size() || t[open] != '(') {
                result.unreached.push_back({ s.file, s.line, s.column, "not changed: " + where(s) + " uses '" + name + "' without calling it: its arguments can't be rewritten" });
                continue;
            }
            const std::size_t close = matchingParen(t, open);
            if (close == std::string::npos) {
                result.unreached.push_back({ s.file, s.line, s.column, "call not changed: " + where(s) + ": its ')' wasn't found" });
                continue;
            }
            const std::vector<std::string> old = splitArguments(t.substr(open + 1, close - open - 1));
            std::vector<std::string> written;
            std::vector<bool> present;
            for (const CallArgument& a : arguments) {
                if (a.from >= 0 && static_cast<std::size_t>(a.from) < old.size()) {
                    written.push_back(old[static_cast<std::size_t>(a.from)]);
                    present.push_back(true);
                } else if (a.from < 0 && !a.value.empty()) {
                    written.push_back(a.value);
                    present.push_back(true);
                } else {
                    written.emplace_back();
                    present.push_back(false);   // the default is used
                }
            }
            while (!present.empty() && !present.back()) {
                present.pop_back();
                written.pop_back();
            }
            if (std::find(present.begin(), present.end(), false) != present.end()) {
                result.unreached.push_back({ s.file, s.line, s.column,
                                             "call not changed: " + where(s) + " leaves out an argument that one it passes now comes after" });
                continue;
            }
            if (written == old) {
                continue;
            }
            std::string inside;
            for (std::size_t i = 0; i < written.size(); ++i) {
                inside += (i == 0 ? "" : ", ") + written[i];
            }
            changes.push_back({ open + 1, close - open - 1, inside });
        }
        if (!changes.empty()) {
            result.files.push_back({ entry.first, t, applied(t, changes) });
        }
    }
    result.ok = true;
    return result;
}

bool arrowType(const std::string& type) {
    std::string t = trimmed(type);
    while (t.size() >= 5 && t.compare(t.size() - 5, 5, "const") == 0) {
        t = trimmed(t.substr(0, t.size() - 5));
    }
    if (!t.empty() && t.back() == '*') {
        return true;
    }
    for (const char* smart : { "std::unique_ptr<", "std::shared_ptr<", "unique_ptr<", "shared_ptr<" }) {
        if (t.rfind(smart, 0) == 0) {
            return true;
        }
    }
    return false;
}

bool needsDefinition(const std::string& type, const std::string& className) {
    const std::string t = trimmed(type);
    const std::size_t at = t.find(className);
    if (at == std::string::npos) {
        return false;
    }
    std::size_t next = at + className.size();
    skipSpace(t, next);
    // `Shape*` or `Shape&` directly: a declaration is enough. Inside a smart pointer the definition is needed.
    return !(next < t.size() && (t[next] == '*' || t[next] == '&'));
}

std::vector<std::string> namesIn(const std::string& type) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < type.size()) {
        if (!identChar(type[i]) || std::isdigit(static_cast<unsigned char>(type[i])) != 0) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < type.size() && (identChar(type[end]) || type.compare(end, 2, "::") == 0)) {
            end += type.compare(end, 2, "::") == 0 ? 2 : 1;
        }
        const std::string name = type.substr(i, end - i);
        if (identifierProblem(name.substr(name.rfind(':') == std::string::npos ? 0 : name.rfind(':') + 1)).empty()) {
            out.push_back(name);
        }
        i = end;
    }
    return out;
}

std::string withInclude(const std::string& text, const std::string& spelled) {
    const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::size_t lastInclude = std::string::npos;
    std::size_t pragmaOnce = std::string::npos;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        const std::size_t next = end == std::string::npos ? text.size() : end + 1;
        const std::string line = trimmed(text.substr(at, next - at));
        if (line.rfind("#include", 0) == 0) {
            const std::string target = trimmed(line.substr(8));
            if (target == "\"" + spelled + "\"" || target == "<" + spelled + ">") {
                return text;
            }
            lastInclude = next;
        } else if (line == "#pragma once") {
            pragmaOnce = next;
        }
        at = next;
    }
    const std::string directive = "#include \"" + spelled + "\"" + newline;
    if (lastInclude != std::string::npos) {
        std::string out = text;
        if (lastInclude > 0 && text[lastInclude - 1] != '\n') {
            return out + newline + directive;
        }
        return out.insert(lastInclude, directive);
    }
    if (pragmaOnce != std::string::npos) {
        // Right under #pragma once, a blank line before what follows.
        const bool blankNext = text.compare(pragmaOnce, newline.size(), newline) == 0;
        return std::string(text).insert(pragmaOnce, directive + (blankNext ? std::string() : newline));
    }
    return directive + newline + text;
}

std::vector<std::string> standardHeadersFor(const std::string& type) {
    static const std::pair<const char*, const char*> known[] = {
        { "unique_ptr", "memory" }, { "shared_ptr", "memory" }, { "weak_ptr", "memory" }, { "make_unique", "memory" },
        { "make_shared", "memory" }, { "vector", "vector" }, { "map", "map" }, { "multimap", "map" },
        { "unordered_map", "unordered_map" }, { "list", "list" }, { "deque", "deque" }, { "set", "set" }, { "multiset", "set" },
        { "unordered_set", "unordered_set" }, { "optional", "optional" }, { "string", "string" }, { "wstring", "string" },
        { "string_view", "string_view" }, { "array", "array" }, { "function", "functional" }, { "variant", "variant" },
        { "pair", "utility" }, { "tuple", "tuple" }, { "size_t", "cstddef" }, { "int64_t", "cstdint" }, { "uint64_t", "cstdint" },
        { "int32_t", "cstdint" }, { "uint32_t", "cstdint" }, { "uint8_t", "cstdint" },
    };
    std::set<std::string> out;
    for (const std::string& name : namesIn(type)) {
        if (name.compare(0, 5, "std::") != 0) {
            continue;
        }
        const std::string last = name.substr(5);
        for (const auto& k : known) {
            if (last == k.first) {
                out.insert(k.second);
            }
        }
    }
    return std::vector<std::string>(out.begin(), out.end());
}

std::string withSystemInclude(const std::string& text, const std::string& header) {
    const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const std::string directive = "#include <" + header + ">" + newline;
    std::size_t blockStart = std::string::npos;   // the first system include's line
    std::size_t blockEnd = std::string::npos;     // past the block's last line
    bool blockDone = false;
    std::size_t sortedAt = std::string::npos;     // the first line in the block that sorts after `header`
    std::size_t lastInclude = std::string::npos;
    std::size_t pragmaOnce = std::string::npos;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        const std::size_t next = end == std::string::npos ? text.size() : end + 1;
        const std::string line = trimmed(text.substr(at, next - at));
        if (line.rfind("#include", 0) == 0) {
            const std::string target = trimmed(line.substr(8));
            if (target == "<" + header + ">" || target == "\"" + header + "\"") {
                return text;
            }
            const bool system = !target.empty() && target[0] == '<';
            if (system && !blockDone) {
                if (blockStart == std::string::npos) {
                    blockStart = at;
                }
                blockEnd = next;
                const std::size_t close = target.find('>');
                if (sortedAt == std::string::npos && target.substr(1, close == std::string::npos ? std::string::npos : close - 1) > header) {
                    sortedAt = at;
                }
            } else if (blockStart != std::string::npos) {
                blockDone = true;
            }
            lastInclude = next;
        } else if (line == "#pragma once") {
            pragmaOnce = next;
        } else if (blockStart != std::string::npos && !line.empty()) {
            blockDone = true;
        }
        at = next;
    }
    std::string out = text;
    if (blockStart != std::string::npos) {
        const std::size_t where = sortedAt != std::string::npos ? sortedAt : blockEnd;
        if (where > 0 && out[where - 1] != '\n') {
            return out.insert(where, newline + directive.substr(0, directive.size() - newline.size()));
        }
        return out.insert(where, directive);
    }
    const std::size_t after = pragmaOnce != std::string::npos ? pragmaOnce : lastInclude;
    if (after == std::string::npos) {
        return directive + newline + text;
    }
    std::string prefix = after > 0 && out[after - 1] != '\n' ? newline : std::string();
    const bool blankNext = out.compare(after, newline.size(), newline) == 0 || after >= out.size();
    if (pragmaOnce == std::string::npos) {
        // After the last #include: a blank line before the new block.
        return out.insert(after, prefix + newline + directive);
    }
    return out.insert(after, prefix + directive + (blankNext ? std::string() : newline));
}

std::string withForwardDeclaration(const std::string& text, const std::string& qualifiedName, bool isStruct) {
    const std::size_t colon = qualifiedName.rfind("::");
    const std::string name = colon == std::string::npos ? qualifiedName : qualifiedName.substr(colon + 2);
    const std::string scope = colon == std::string::npos ? std::string() : qualifiedName.substr(0, colon);
    const std::string keyword = isStruct ? "struct" : "class";
    for (const char* k : { "class ", "struct " }) {
        const std::string declared = std::string(k) + name + ";";
        if (text.find(declared) != std::string::npos) {
            return text;
        }
    }
    const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string line = keyword + " " + name + ";";
    if (!scope.empty()) {
        line = "namespace " + scope + " { " + line + " }";
    }
    // After the last #include (or #pragma once), past one blank line.
    std::size_t before = 0;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t end = text.find('\n', at);
        const std::size_t next = end == std::string::npos ? text.size() : end + 1;
        const std::string l = trimmed(text.substr(at, next - at));
        if (l.rfind("#include", 0) == 0 || l == "#pragma once") {
            before = next;
        }
        at = next;
    }
    if (before == 0) {
        return line + newline + newline + text;
    }
    return std::string(text).insert(before, newline + line + newline);
}

namespace {

// "std::vector<X>" with prefix "std::vector" (or "vector"): the arguments; false when it isn't that template.
bool templateOf(const std::string& type, const char* const* names, std::size_t count, std::string& which, std::vector<std::string>& arguments) {
    const std::string t = trimmed(type);
    for (std::size_t i = 0; i < count; ++i) {
        for (const std::string& name : { std::string(names[i]), std::string(names[i]).substr(5) }) {
            if (t.size() > name.size() + 1 && t.compare(0, name.size(), name) == 0 && t.back() == '>') {
                std::size_t open = name.size();
                skipSpace(t, open);
                if (open < t.size() && t[open] == '<') {
                    which = name;
                    arguments = splitArguments(t.substr(open + 1, t.size() - open - 2));
                    return true;
                }
            }
        }
    }
    return false;
}

bool isManyContainer(const std::string& c) {
    for (const char* name : { "std::vector", "std::list", "std::deque", "std::set", "vector", "list", "deque", "set" }) {
        if (c == name) {
            return true;
        }
    }
    return false;
}

bool isKeyedContainer(const std::string& c) {
    for (const char* name : { "std::map", "std::unordered_map", "map", "unordered_map" }) {
        if (c == name) {
            return true;
        }
    }
    return false;
}

bool isOwning(Ownership o) {
    return o == Ownership::Unique || o == Ownership::Shared;
}

// The keyword or identifier ending just before `at` (spaces skipped); "" when the text before isn't one.
std::string wordBefore(const std::string& t, std::size_t at) {
    std::size_t end = at;
    while (end > 0 && std::isspace(static_cast<unsigned char>(t[end - 1])) != 0) {
        --end;
    }
    std::size_t begin = end;
    while (begin > 0 && identChar(t[begin - 1])) {
        --begin;
    }
    return t.substr(begin, end - begin);
}

// The character before `at`, spaces skipped (0 at the start).
char charBefore(const std::string& t, std::size_t at) {
    while (at > 0 && std::isspace(static_cast<unsigned char>(t[at - 1])) != 0) {
        --at;
    }
    return at == 0 ? '\0' : t[at - 1];
}

// The name at `at` is a declaration's (`std::shared_ptr<Shape> shape_;`): a type is written right before it.
bool declaresHere(const std::string& t, std::size_t at) {
    const char c = charBefore(t, at);
    if (c == '>' || c == '*' || c == '&') {
        // `a > b`, `x * y` aside: a declaration is followed by ; = { or (
        std::size_t next = at;
        while (next < t.size() && identChar(t[next])) {
            ++next;
        }
        skipSpace(t, next);
        return next < t.size() && (t[next] == ';' || t[next] == '=' || t[next] == '{');
    }
    const std::string w = wordBefore(t, at);
    if (w.empty() || std::isdigit(static_cast<unsigned char>(w[0])) != 0) {
        return false;
    }
    for (const char* keyword : { "return", "delete", "throw", "co_return", "case", "sizeof", "else", "do", "co_await", "co_yield" }) {
        if (w == keyword) {
            return false;
        }
    }
    return true;
}

// Where `name` (ending at `next`) is assigned or handed what makes it: `= std::make_unique<T>(`, `(std::make_shared<T>()`,
// `.push_back(new T)`, `[key] = std::make_unique<T>()`. The offset of `make_unique` / `make_shared` / `new` (npos: none),
// and where `std::` starts before it.
std::size_t creationAfter(const std::string& t, std::size_t next, std::size_t& qualified) {
    skipSpace(t, next);
    if (next < t.size() && t[next] == '[') {
        int depth = 0;
        for (; next < t.size(); ++next) {
            if (t[next] == '[') {
                ++depth;
            } else if (t[next] == ']' && --depth == 0) {
                ++next;
                break;
            }
        }
        skipSpace(t, next);
    }
    if (next < t.size() && t[next] == '=' && (next + 1 >= t.size() || t[next + 1] != '=')) {
        ++next;
    } else if (next < t.size() && (t[next] == '(' || t[next] == '{')) {
        ++next;
    } else if (next < t.size() && t[next] == '.') {
        std::size_t word = next + 1;
        std::size_t end = word;
        while (end < t.size() && identChar(t[end])) {
            ++end;
        }
        const std::string call = t.substr(word, end - word);
        skipSpace(t, end);
        if ((call != "push_back" && call != "emplace_back" && call != "push_front" && call != "reset") || end >= t.size() || t[end] != '(') {
            return std::string::npos;
        }
        next = end + 1;
    } else {
        return std::string::npos;
    }
    skipSpace(t, next);
    qualified = next;
    if (t.compare(next, 5, "std::") == 0) {
        next += 5;
    }
    for (const char* maker : { "make_unique", "make_shared", "new" }) {
        const std::size_t n = std::string(maker).size();
        if (t.compare(next, n, maker) == 0 && (next + n >= t.size() || !identChar(t[next + n]))) {
            if (std::string(maker) == "new") {
                qualified = next;
            }
            return next;
        }
    }
    return std::string::npos;
}

bool isMember(const std::string& t, std::size_t dot, const char* const* names, std::size_t count) {
    std::size_t word = dot + 1;
    std::size_t end = word;
    while (end < t.size() && identChar(t[end])) {
        ++end;
    }
    const std::string w = t.substr(word, end - word);
    for (std::size_t i = 0; i < count; ++i) {
        if (w == names[i]) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::string relationType(const RelationShape& s) {
    std::string element;
    switch (s.ownership) {
    case Ownership::Value:
        element = s.count == Count::Optional ? "std::optional<" + s.target + ">" : s.target;
        break;
    case Ownership::Unique:
        element = s.component ? s.target + "*" : "std::unique_ptr<" + s.target + ">";
        break;
    case Ownership::Shared:
        element = "std::shared_ptr<" + s.target + ">";
        break;
    case Ownership::Weak:
        element = "std::weak_ptr<" + s.target + ">";
        break;
    case Ownership::Refers:
        element = s.target + "*";
        break;
    }
    if (s.count == Count::Many) {
        return (isManyContainer(s.container) ? s.container : std::string("std::vector")) + "<" + element + ">";
    }
    if (s.count == Count::Keyed) {
        return (isKeyedContainer(s.container) ? s.container : std::string("std::map")) + "<" +
               (trimmed(s.key).empty() ? std::string("std::string") : trimmed(s.key)) + ", " + element + ">";
    }
    return element;
}

bool relationShapeOf(const std::string& type, RelationShape& shape) {
    shape = RelationShape();
    std::string t = trimmed(type);
    static const char* const many[] = { "std::vector", "std::list", "std::deque", "std::set", "std::array" };
    static const char* const keyed[] = { "std::map", "std::unordered_map" };
    std::string which;
    std::vector<std::string> arguments;
    if (templateOf(t, many, 5, which, arguments) && !arguments.empty()) {
        shape.count = Count::Many;
        shape.container = which;
        t = arguments[0];
    } else if (templateOf(t, keyed, 2, which, arguments) && arguments.size() >= 2) {
        shape.count = Count::Keyed;
        shape.container = which;
        shape.key = arguments[0];
        t = arguments[1];
    }
    static const char* const optional[] = { "std::optional" };
    static const char* const unique[] = { "std::unique_ptr" };
    static const char* const shared[] = { "std::shared_ptr" };
    static const char* const weak[] = { "std::weak_ptr" };
    if (templateOf(t, optional, 1, which, arguments) && !arguments.empty()) {
        shape.ownership = Ownership::Value;
        if (shape.count == Count::One) {
            shape.count = Count::Optional;
        }
        t = arguments[0];
    } else if (templateOf(t, unique, 1, which, arguments) && !arguments.empty()) {
        shape.ownership = Ownership::Unique;
        t = arguments[0];
    } else if (templateOf(t, shared, 1, which, arguments) && !arguments.empty()) {
        shape.ownership = Ownership::Shared;
        t = arguments[0];
    } else if (templateOf(t, weak, 1, which, arguments) && !arguments.empty()) {
        shape.ownership = Ownership::Weak;
        t = arguments[0];
    } else if (!t.empty() && (t.back() == '*' || t.back() == '&')) {
        shape.ownership = Ownership::Refers;
        t = trimmed(t.substr(0, t.size() - 1));
        if (t.compare(0, 6, "const ") == 0) {
            t = trimmed(t.substr(6));
        }
    }
    shape.target = trimmed(t);
    return !shape.target.empty() && shape.target.find("...") == std::string::npos;
}

std::string relationFieldName(const std::string& target, bool many) {
    std::string name = trimmed(target);
    const std::size_t colon = name.rfind("::");
    if (colon != std::string::npos) {
        name = name.substr(colon + 2);
    }
    const std::size_t angle = name.find('<');
    if (angle != std::string::npos) {
        name = trimmed(name.substr(0, angle));
    }
    if (name.empty()) {
        return "item_";
    }
    name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
    if (many) {
        const char last = name.back();
        const bool vowelBefore = name.size() >= 2 && std::string("aeiou").find(name[name.size() - 2]) != std::string::npos;
        if (last == 's' || last == 'x' || (name.size() >= 2 && (name.compare(name.size() - 2, 2, "ch") == 0 || name.compare(name.size() - 2, 2, "sh") == 0))) {
            name += "es";
        } else if (last == 'y' && !vowelBefore) {
            name = name.substr(0, name.size() - 1) + "ies";
        } else {
            name += "s";
        }
    }
    return name + "_";
}

RelationShape shapeForChoice(RelationChoice choice, const std::string& target, const std::string& key, bool component) {
    RelationShape s;
    s.target = target;
    s.component = component;
    switch (choice) {
    case RelationChoice::HasOneOwned:
        s.ownership = Ownership::Unique;
        break;
    case RelationChoice::HasOneValue:
        s.ownership = Ownership::Value;
        break;
    case RelationChoice::HasManyOwned:
        s.ownership = Ownership::Unique;
        s.count = Count::Many;
        break;
    case RelationChoice::HasManyValue:
        s.ownership = Ownership::Value;
        s.count = Count::Many;
        break;
    case RelationChoice::Keyed:
        s.ownership = Ownership::Unique;
        s.count = Count::Keyed;
        s.key = key;
        break;
    case RelationChoice::RefersOne:
        s.ownership = Ownership::Refers;
        s.component = false;
        break;
    case RelationChoice::RefersMany:
        s.ownership = Ownership::Refers;
        s.count = Count::Many;
        s.component = false;
        break;
    case RelationChoice::Shares:
        s.ownership = Ownership::Shared;
        break;
    case RelationChoice::Weak:
        s.ownership = Ownership::Weak;
        break;
    case RelationChoice::Inherits:
        break;
    }
    return s;
}

ProjectEditResult planUsesThrough(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                  const std::string& via, bool arrow) {
    ProjectEditResult result;
    for (const auto& entry : byFile(uses)) {
        const auto text = texts.find(entry.first);
        if (text == texts.end()) {
            continue;
        }
        const std::string& t = text->second;
        std::vector<Change> changes;
        std::set<std::size_t> seen;
        for (const NameSite& s : entry.second) {
            const std::size_t at = nameAt(t, s.offset, name);
            if (at == std::string::npos || !seen.insert(at).second || declaresHere(t, at)) {
                continue;
            }
            if (s.inMacro) {
                result.unreached.push_back({ s.file, s.line, s.column, "not changed: " + macroReason(t, s) });
                continue;
            }
            if (at >= 2 && t.compare(at - 2, 2, "::") == 0) {
                result.unreached.push_back({ s.file, s.line, s.column, "not changed: '" + name + "' is named through its old class here" });
                continue;
            }
            changes.push_back({ at, 0, via + (arrow ? "->" : ".") });
        }
        if (!changes.empty()) {
            result.files.push_back({ entry.first, t, applied(t, changes) });
        }
    }
    result.ok = true;
    return result;
}

ProjectEditResult planOwnershipUses(const FileTexts& texts, const std::vector<NameSite>& uses, const std::string& name,
                                    const std::string& fromType, const std::string& toType, bool removeDeletes) {
    ProjectEditResult result;
    RelationShape from;
    RelationShape to;
    const bool shaped = relationShapeOf(fromType, from) && relationShapeOf(toType, to);
    const bool toWeak = shaped && to.ownership == Ownership::Weak && from.ownership != Ownership::Weak && to.count == Count::One;
    const bool fromWeak = shaped && from.ownership == Ownership::Weak && to.ownership != Ownership::Weak && from.count == Count::One;
    const bool arrowChange = !toWeak && !fromWeak && arrowType(fromType) != arrowType(toType);
    const bool toPointer = arrowType(toType);
    static const char* const weakMembers[] = { "reset", "swap", "expired", "use_count", "lock", "owner_before" };
    for (const auto& entry : byFile(uses)) {
        const auto text = texts.find(entry.first);
        if (text == texts.end()) {
            continue;
        }
        const std::string& t = text->second;
        std::vector<Change> changes;
        std::set<std::size_t> seen;
        for (const NameSite& s : entry.second) {
            const std::size_t at = nameAt(t, s.offset, name);
            if (at == std::string::npos || !seen.insert(at).second) {
                continue;
            }
            const bool declared = declaresHere(t, at);
            if (s.inMacro) {
                result.unreached.push_back({ s.file, s.line, s.column, "not changed: " + macroReason(t, s) });
                continue;
            }
            std::size_t next = at + name.size();
            skipSpace(t, next);
            // delete name_
            if (wordBefore(t, at) == "delete" || (charBefore(t, at) == ']' && t.rfind("delete", at) != std::string::npos &&
                                                  wordBefore(t, t.rfind('[', at)) == "delete")) {
                if (shaped && to.ownership != Ownership::Refers && to.ownership != Ownership::Value && from.ownership == Ownership::Refers) {
                    const std::size_t del = t.rfind("delete", at);
                    std::size_t end = next;
                    if (end < t.size() && t[end] == ';') {
                        ++end;
                    }
                    if (removeDeletes && end > next) {
                        // The whole line when the statement is all of it.
                        std::size_t lineStart = del;
                        while (lineStart > 0 && (t[lineStart - 1] == ' ' || t[lineStart - 1] == '\t')) {
                            --lineStart;
                        }
                        std::size_t lineEnd = end;
                        while (lineEnd < t.size() && (t[lineEnd] == ' ' || t[lineEnd] == '\t' || t[lineEnd] == '\r')) {
                            ++lineEnd;
                        }
                        if ((lineStart == 0 || t[lineStart - 1] == '\n') && (lineEnd >= t.size() || t[lineEnd] == '\n')) {
                            changes.push_back({ lineStart, (lineEnd < t.size() ? lineEnd + 1 : lineEnd) - lineStart, std::string() });
                        } else {
                            changes.push_back({ del, end - del, std::string() });
                        }
                    } else {
                        Unreached u{ s.file, s.line, s.column, "deletes the object '" + name + "' now owns: a double delete" };
                        result.unreached.push_back(u);
                    }
                }
                continue;
            }
            // How it is made.
            std::size_t qualified = 0;
            const std::size_t maker = shaped ? creationAfter(t, at + name.size(), qualified) : std::string::npos;
            if (maker != std::string::npos) {
                const bool isNew = t.compare(maker, 3, "new") == 0;
                if (to.ownership == Ownership::Refers && isOwning(from.ownership) && !isNew) {
                    result.unreached.push_back({ s.file, s.line, s.column,
                                                 "nothing owns what is made here now that '" + name + "' only refers to it", true });
                } else if (from.ownership == Ownership::Unique && to.ownership == Ownership::Shared && t.compare(maker, 11, "make_unique") == 0) {
                    changes.push_back({ maker, 11, "make_shared" });
                } else if (from.ownership == Ownership::Shared && to.ownership == Ownership::Unique && !to.component &&
                           t.compare(maker, 11, "make_shared") == 0) {
                    changes.push_back({ maker, 11, "make_unique" });
                } else if (isNew && from.ownership == Ownership::Refers && isOwning(to.ownership) && !to.component) {
                    // new T(args) -> std::make_unique<T>(args)
                    std::size_t typeBegin = maker + 3;
                    skipSpace(t, typeBegin);
                    std::size_t typeEnd = typeBegin;
                    int angle = 0;
                    while (typeEnd < t.size() && (identChar(t[typeEnd]) || t[typeEnd] == ':' || t[typeEnd] == '<' || t[typeEnd] == '>' ||
                                                  (angle > 0 && t[typeEnd] != ';'))) {
                        angle += t[typeEnd] == '<' ? 1 : (t[typeEnd] == '>' ? -1 : 0);
                        ++typeEnd;
                    }
                    const std::string spelled = trimmed(t.substr(typeBegin, typeEnd - typeBegin));
                    std::size_t after = typeEnd;
                    skipSpace(t, after);
                    const std::string make = std::string(to.ownership == Ownership::Shared ? "std::make_shared<" : "std::make_unique<") + spelled + ">";
                    if (!spelled.empty() && after < t.size() && t[after] == '(') {
                        changes.push_back({ maker, after - maker, make });
                    } else if (!spelled.empty() && after < t.size() && t[after] == '{') {
                        const std::size_t close = t.find('}', after);
                        if (close != std::string::npos) {
                            changes.push_back({ maker, close + 1 - maker, make + "(" + t.substr(after + 1, close - after - 1) + ")" });
                        }
                    } else if (!spelled.empty()) {
                        changes.push_back({ maker, typeEnd - maker, make + "()" });
                    }
                }
                continue;
            }
            if (declared) {
                continue;
            }
            if (toWeak) {
                const bool assigned = next < t.size() && t[next] == '=' && (next + 1 >= t.size() || t[next + 1] != '=');
                const bool constructed = next < t.size() && (t[next] == '(' || t[next] == '{') && charBefore(t, at) != '!' &&
                                         (charBefore(t, at) == ':' || charBefore(t, at) == ',');
                const bool weakCall = next < t.size() && t[next] == '.' && isMember(t, next, weakMembers, 6);
                if (!assigned && !constructed && !weakCall) {
                    changes.push_back({ at + name.size(), 0, ".lock()" });
                }
                continue;
            }
            if (fromWeak) {
                if (t.compare(next, 7, ".lock()") == 0) {
                    changes.push_back({ next, 7, std::string() });
                }
                continue;
            }
            if (arrowChange) {
                if (toPointer && next < t.size() && t[next] == '.' && (next + 1 >= t.size() || (t[next + 1] != '.' && t[next + 1] != '*' &&
                                                                                                std::isdigit(static_cast<unsigned char>(t[next + 1])) == 0))) {
                    changes.push_back({ next, 1, "->" });
                } else if (!toPointer && t.compare(next, 2, "->") == 0 && (next + 2 >= t.size() || t[next + 2] != '*')) {
                    changes.push_back({ next, 2, "." });
                }
            }
        }
        if (!changes.empty()) {
            result.files.push_back({ entry.first, t, applied(t, changes) });
        }
    }
    result.ok = true;
    return result;
}

}  // namespace cpptools_codegen
