#include <lex/json5_edit.h>

#include <lex/json5_parser.h>

#include <cwchar>
#include <cwctype>

namespace lex {
namespace json5 {

namespace {

constexpr std::wstring_view kIndentStep = L"  ";

bool isIdentifier(std::wstring_view key) {
    if (key.empty() || std::iswdigit(key[0])) {
        return false;
    }
    for (wchar_t c : key) {
        if (!std::iswalnum(c) && c != L'_' && c != L'$') {
            return false;
        }
    }
    return true;
}

std::wstring keyText(std::wstring_view key) {
    return isIdentifier(key) ? std::wstring(key) : quote(key);
}

// The whitespace that starts the line `offset` is on.
std::wstring indentOf(std::wstring_view source, std::size_t offset) {
    std::size_t lineStart = source.rfind(L'\n', offset == 0 ? 0 : offset - 1);
    lineStart = lineStart == std::wstring_view::npos ? 0 : lineStart + 1;
    std::size_t end = lineStart;
    while (end < source.size() && (source[end] == L' ' || source[end] == L'\t')) {
        ++end;
    }
    return std::wstring(source.substr(lineStart, end - lineStart));
}

const ASTNode* propertyNamed(const ASTNode& object, const std::wstring& key) {
    for (const ASTNodePtr& child : object.children()) {
        if (child && child->type == ASTNodeType::Property && child->key == key) {
            return child.get();
        }
    }
    return nullptr;
}

// "key: value" for keyPath[from..], the inner keys as nested one-line objects.
std::wstring member(const std::vector<std::wstring>& keyPath, std::size_t from, std::wstring_view rawValue) {
    std::wstring value(rawValue);
    for (std::size_t i = keyPath.size() - 1; i > from; --i) {
        value = L"{ " + keyText(keyPath[i]) + L": " + value + L" }";
    }
    return keyText(keyPath[from]) + L": " + value;
}

}  // namespace

std::wstring quote(std::wstring_view text) {
    std::wstring out = L"\"";
    for (wchar_t c : text) {
        if (c == L'"' || c == L'\\') {
            out += L'\\';
            out += c;
        } else if (c == L'\n') {
            out += L"\\n";
        } else if (c == L'\r') {
            out += L"\\r";
        } else if (c == L'\t') {
            out += L"\\t";
        } else if (c < 0x20) {
            wchar_t escaped[8] = {};
            std::swprintf(escaped, 8, L"\\u%04X", static_cast<unsigned>(c));
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + L"\"";
}

std::optional<std::wstring> setValue(std::wstring_view source, const std::vector<std::wstring>& keyPath, std::wstring_view rawValue) {
    if (keyPath.empty()) {
        return std::nullopt;
    }
    bool blank = true;
    for (wchar_t c : source) {
        if (!std::iswspace(c)) {
            blank = false;
            break;
        }
    }
    if (blank) {
        return L"{\n" + std::wstring(kIndentStep) + member(keyPath, 0, rawValue) + L"\n}\n";
    }
    const ParseResult parsed = parse(source);
    if (!parsed.ok() || parsed.root->type != ASTNodeType::Object) {
        return std::nullopt;
    }
    const ASTNode* object = parsed.root.get();
    for (std::size_t i = 0; i < keyPath.size(); ++i) {
        const ASTNode* property = propertyNamed(*object, keyPath[i]);
        if (property == nullptr) {
            // Added at the end of `object`, after its last member.
            const std::wstring text = member(keyPath, i, rawValue);
            const ASTNode* last = nullptr;
            for (const ASTNodePtr& child : object->children()) {
                if (child && child->type == ASTNodeType::Property) {
                    last = child.get();
                }
            }
            std::wstring out(source);
            if (last == nullptr) {
                const std::wstring outer = indentOf(source, object->startOffset);
                const std::wstring inner = outer + std::wstring(kIndentStep);
                if (object->children().empty()) {
                    // "{}" or "{ }": rewritten whole.
                    out.replace(object->startOffset, object->endOffset - object->startOffset, L"{\n" + inner + text + L"\n" + outer + L"}");
                } else {
                    out.insert(object->startOffset + 1, L"\n" + inner + text + L",");   // before its comments
                }
                return out;
            }
            const std::wstring indent = indentOf(source, last->startOffset);
            std::size_t at = last->endOffset;
            while (at < source.size() && (source[at] == L' ' || source[at] == L'\t')) {
                ++at;
            }
            if (at < source.size() && source[at] == L',') {
                out.insert(at + 1, L"\n" + indent + text + L",");   // keeps the trailing-comma style
            } else {
                out.insert(last->endOffset, L",\n" + indent + text);
            }
            return out;
        }
        const ASTNode* value = property->valueNode();
        if (value == nullptr) {
            return std::nullopt;
        }
        if (i + 1 == keyPath.size()) {
            std::wstring out(source);
            out.replace(value->startOffset, value->endOffset - value->startOffset, rawValue);
            return out;
        }
        if (value->type != ASTNodeType::Object) {
            return std::nullopt;
        }
        object = value;
    }
    return std::nullopt;
}

std::optional<std::wstring> removeValue(std::wstring_view source, const std::vector<std::wstring>& keyPath) {
    if (keyPath.empty()) {
        return std::nullopt;
    }
    bool blank = true;
    for (wchar_t c : source) {
        if (!std::iswspace(c)) {
            blank = false;
            break;
        }
    }
    if (blank) {
        return std::wstring(source);
    }
    const ParseResult parsed = parse(source);
    if (!parsed.ok() || parsed.root->type != ASTNodeType::Object) {
        return std::nullopt;
    }
    // The property chain down to the key; each entry's object is the one holding it.
    std::vector<std::pair<const ASTNode*, const ASTNode*>> chain;   // (object, property)
    const ASTNode* object = parsed.root.get();
    for (std::size_t i = 0; i < keyPath.size(); ++i) {
        const ASTNode* property = propertyNamed(*object, keyPath[i]);
        if (property == nullptr) {
            return std::wstring(source);
        }
        chain.emplace_back(object, property);
        if (i + 1 == keyPath.size()) {
            break;
        }
        const ASTNode* value = property->valueNode();
        if (value == nullptr) {
            return std::nullopt;
        }
        if (value->type != ASTNodeType::Object) {
            return std::wstring(source);
        }
        object = value;
    }
    // Climb while the holding object would be left empty (and is not the root).
    std::size_t level = chain.size() - 1;
    while (level > 0 && chain[level].first->children().size() == 1) {
        --level;
    }
    const ASTNode* property = chain[level].second;

    std::size_t start = property->startOffset;
    std::size_t end = property->endOffset;
    std::size_t after = end;
    while (after < source.size() && (source[after] == L' ' || source[after] == L'\t')) {
        ++after;
    }
    if (after < source.size() && source[after] == L',') {
        end = after + 1;
        while (end < source.size() && (source[end] == L' ' || source[end] == L'\t')) {
            ++end;   // up to a comment or the next member on the line
        }
    } else {
        // The last member: take the comma before it, if only whitespace lies between.
        std::size_t before = start;
        while (before > 0 && std::iswspace(source[before - 1])) {
            --before;
        }
        if (before > 0 && source[before - 1] == L',') {
            start = before - 1;
        }
    }
    // A member on a line of its own takes the line with it.
    std::size_t lineStart = start;
    while (lineStart > 0 && (source[lineStart - 1] == L' ' || source[lineStart - 1] == L'\t')) {
        --lineStart;
    }
    std::size_t lineEnd = end;
    while (lineEnd < source.size() && (source[lineEnd] == L' ' || source[lineEnd] == L'\t' || source[lineEnd] == L'\r')) {
        ++lineEnd;
    }
    if ((lineStart == 0 || source[lineStart - 1] == L'\n') && lineEnd < source.size() && source[lineEnd] == L'\n') {
        start = lineStart;
        end = lineEnd + 1;
    }
    std::wstring out(source);
    out.erase(start, end - start);
    return out;
}

}  // namespace json5
}  // namespace lex
