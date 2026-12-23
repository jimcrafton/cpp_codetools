#include <lex/json5_edit.h>

#include <lex/json5_hash.h>
#include <lex/json5_parser.h>

#include <cwchar>
#include <cwctype>
#include <utility>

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

std::optional<std::wstring> appendValue(std::wstring_view source, const std::vector<std::wstring>& keyPath, std::wstring_view rawValue) {
    const ParseResult parsed = parse(source);
    const ASTNode* at = parsed.ok() && parsed.root ? parsed.root.get() : nullptr;
    for (std::size_t i = 0; at != nullptr && i < keyPath.size(); ++i) {
        const ASTNode* property = at->type == ASTNodeType::Object ? propertyNamed(*at, keyPath[i]) : nullptr;
        at = property != nullptr ? property->valueNode() : nullptr;
    }
    if (at == nullptr) {
        return setValue(source, keyPath, L"[" + std::wstring(rawValue) + L"]");
    }
    if (at->type != ASTNodeType::Array) {
        return std::nullopt;
    }
    std::wstring out(source);
    const ASTNode* last = nullptr;
    for (const ASTNodePtr& child : at->children()) {
        if (child && !child->isComment()) {
            last = child.get();
        }
    }
    if (last == nullptr) {
        const std::wstring outer = indentOf(source, at->startOffset);
        const std::wstring inner = outer + std::wstring(kIndentStep);
        if (at->children().empty()) {
            out.replace(at->startOffset, at->endOffset - at->startOffset, L"[\n" + inner + std::wstring(rawValue) + L",\n" + outer + L"]");
        } else {
            out.insert(at->startOffset + 1, L"\n" + inner + std::wstring(rawValue) + L",");   // before its comments
        }
        return out;
    }
    const std::wstring indent = indentOf(source, last->startOffset);
    const std::size_t lineStart = last->startOffset == 0 ? std::wstring_view::npos : source.rfind(L'\n', last->startOffset - 1);
    const bool ownLine = lineStart != std::wstring_view::npos && lineStart + 1 + indent.size() == last->startOffset;
    const std::wstring gap = ownLine ? L"\n" + indent : std::wstring(L" ");
    std::size_t comma = last->endOffset;
    while (comma < source.size() && std::iswspace(source[comma])) {
        ++comma;
    }
    const bool trailing = comma < source.size() && source[comma] == L',';   // the style to keep
    std::size_t insertAt = trailing ? comma + 1 : last->endOffset;
    if (ownLine) {
        // A comment after it on its line is about it, so the new element goes below that.
        for (std::size_t next = insertAt; next < source.size() && source[next] != L'\n' && source[next] != L'\r';) {
            if (source[next] == L' ' || source[next] == L'\t') {
                ++next;
            } else if (source.substr(next, 2) == L"//") {
                const std::size_t end = source.find_first_of(L"\r\n", next);
                insertAt = next = end == std::wstring_view::npos ? source.size() : end;
            } else if (source.substr(next, 2) == L"/*") {
                insertAt = next = source.find(L"*/", next) + 2;   // it parsed, so it ends
            } else {
                break;
            }
        }
    }
    out.insert(insertAt, gap + std::wstring(rawValue) + (trailing ? L"," : L""));
    if (!trailing) {
        out.insert(last->endOffset, L",");
    }
    return out;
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

namespace {

// rewriteAs(): one pass over the two trees, building the result from slices of source and target.
class Rewriter {
public:
    Rewriter(std::wstring_view source, std::wstring_view target)
        : src_(source), tgt_(target), newline_(source.find(L"\r\n") != std::wstring_view::npos ? L"\r\n" : L"\n") {}

    std::wstring value(const ASTNode& from, const ASTNode& to) const {
        if (from.structuralHash == to.structuralHash) {
            return slice(src_, from);
        }
        if (from.type == to.type && from.isContainer()) {
            return container(from, to);
        }
        return reindented(to, indentOf(src_, from.startOffset));
    }

private:
    // One member or element of a source container, cut so that what sits beside it moves with it.
    struct Piece {
        std::wstring lead;      // before it: the line break, indentation, comments on lines of their own
        const ASTNode* node = nullptr;
        std::wstring gap;       // between it and its comma
        bool comma = false;
        std::wstring trailer;   // a comment on the same line, after the comma
    };

    static std::wstring slice(std::wstring_view text, const ASTNode& node) {
        return std::wstring(text.substr(node.startOffset, node.endOffset - node.startOffset));
    }

    // Target's text for `node`, its later lines moved from target's indentation to `indent`.
    std::wstring reindented(const ASTNode& node, const std::wstring& indent) const {
        const std::wstring from = indentOf(tgt_, node.startOffset);
        const std::wstring text = slice(tgt_, node);
        std::wstring out;
        std::size_t at = 0;
        while (true) {
            const std::size_t br = text.find(L'\n', at);
            if (br == std::wstring::npos) {
                out.append(text, at, std::wstring::npos);
                break;
            }
            std::size_t end = br;
            if (end > at && text[end - 1] == L'\r') {
                --end;
            }
            out.append(text, at, end - at);
            out += newline_;
            at = br + 1;
            if (text.compare(at, from.size(), from) == 0) {
                at += from.size();
                out += indent;
            }
        }
        return out;
    }

    // Past whitespace (line breaks too) and comments, from `at`.
    std::size_t skipBlank(std::size_t at, std::size_t end) const {
        while (at < end) {
            const wchar_t c = src_[at];
            if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
                ++at;
            } else if (c == L'/' && at + 1 < end && src_[at + 1] == L'/') {
                const std::size_t br = src_.find(L'\n', at);
                at = br == std::wstring_view::npos || br > end ? end : br;
            } else if (c == L'/' && at + 1 < end && src_[at + 1] == L'*') {
                const std::size_t close = src_.find(L"*/", at + 2);
                at = close == std::wstring_view::npos || close + 2 > end ? end : close + 2;
            } else {
                break;
            }
        }
        return at;
    }

    // Spaces and one comment on the same line from `at`; `at` itself when there is no comment.
    std::size_t sameLineComment(std::size_t at, std::size_t end) const {
        std::size_t p = at;
        while (p < end && (src_[p] == L' ' || src_[p] == L'\t')) {
            ++p;
        }
        if (p + 1 >= end || src_[p] != L'/') {
            return at;
        }
        if (src_[p + 1] == L'/') {
            std::size_t br = src_.find(L'\n', p);
            br = br == std::wstring_view::npos || br > end ? end : br;
            if (br > p && src_[br - 1] == L'\r') {
                --br;
            }
            return br;
        }
        if (src_[p + 1] == L'*') {
            const std::size_t close = src_.find(L"*/", p + 2);
            if (close != std::wstring_view::npos && close + 2 <= end &&
                src_.substr(p, close - p).find(L'\n') == std::wstring_view::npos) {
                return close + 2;
            }
        }
        return at;
    }

    static std::vector<const ASTNode*> members(const ASTNode& node) {
        std::vector<const ASTNode*> out;
        for (const ASTNodePtr& child : node.children()) {
            if (child && !child->isComment()) {
                out.push_back(child.get());
            }
        }
        return out;
    }

    // The identity an array element is matched by.
    static std::wstring elementKey(const ASTNode& node) {
        if (node.type == ASTNodeType::Object) {
            std::wstring key;
            for (const wchar_t* field : { L"type", L"name" }) {
                const ASTNode* property = propertyNamed(node, field);
                const ASTNode* v = property != nullptr ? property->valueNode() : nullptr;
                if (v != nullptr && v->type == ASTNodeType::Primitive && v->primitive == PrimitiveKind::String) {
                    key += std::wstring(field) + L"=" + decodeString(v->text()) + L";";
                }
            }
            if (key.find(L"name=") != std::wstring::npos) {
                return key;
            }
        }
        return L"#" + std::to_wstring(node.structuralHash);
    }

    // For each target member, the source member it continues (npos: a new one).
    std::vector<std::size_t> match(const ASTNode& from, const ASTNode& to, const std::vector<const ASTNode*>& old,
                                   const std::vector<const ASTNode*>& now) const {
        std::vector<std::size_t> matched(now.size(), static_cast<std::size_t>(-1));
        if (from.type == ASTNodeType::Object) {
            std::vector<bool> used(old.size(), false);
            for (std::size_t j = 0; j < now.size(); ++j) {
                for (std::size_t i = 0; i < old.size(); ++i) {
                    if (!used[i] && old[i]->key == now[j]->key) {
                        matched[j] = i;
                        used[i] = true;
                        break;
                    }
                }
            }
            return matched;
        }
        // Arrays: the longest common run of identities, in order.
        std::vector<std::wstring> a, b;
        for (const ASTNode* n : old) {
            a.push_back(elementKey(*n));
        }
        for (const ASTNode* n : now) {
            b.push_back(elementKey(*n));
        }
        std::vector<std::vector<std::size_t>> lcs(a.size() + 1, std::vector<std::size_t>(b.size() + 1, 0));
        for (std::size_t i = a.size(); i-- > 0;) {
            for (std::size_t j = b.size(); j-- > 0;) {
                if (a[i] == b[j]) {
                    lcs[i][j] = lcs[i + 1][j + 1] + 1;
                } else {
                    lcs[i][j] = lcs[i + 1][j] > lcs[i][j + 1] ? lcs[i + 1][j] : lcs[i][j + 1];
                }
            }
        }
        std::size_t i = 0;
        std::size_t j = 0;
        std::size_t gapOld = 0;
        std::size_t gapNew = 0;
        auto pairGap = [&](std::size_t oldEnd, std::size_t newEnd) {
            // Between two anchors: an unnamed container stands in for the one of its kind it replaced.
            std::size_t o = gapOld;
            for (std::size_t n = gapNew; n < newEnd && o < oldEnd; ++n) {
                if (now[n]->isContainer() && now[n]->type == old[o]->type && b[n][0] == L'#' && a[o][0] == L'#') {
                    matched[n] = o++;
                }
            }
        };
        while (i < a.size() && j < b.size()) {
            if (a[i] == b[j]) {
                pairGap(i, j);
                matched[j] = i;
                ++i;
                ++j;
                gapOld = i;
                gapNew = j;
            } else if (lcs[i + 1][j] >= lcs[i][j + 1]) {
                ++i;
            } else {
                ++j;
            }
        }
        pairGap(old.size(), now.size());
        return matched;
    }

    std::wstring container(const ASTNode& from, const ASTNode& to) const {
        const std::vector<const ASTNode*> old = members(from);
        const std::vector<const ASTNode*> now = members(to);
        if (old.empty() || now.empty()) {
            return reindented(to, indentOf(src_, from.startOffset));
        }
        const std::size_t close = from.endOffset - 1;

        std::vector<Piece> pieces(old.size());
        std::size_t at = from.startOffset + 1;
        for (std::size_t i = 0; i < old.size(); ++i) {
            Piece& piece = pieces[i];
            piece.node = old[i];
            piece.lead = std::wstring(src_.substr(at, old[i]->startOffset - at));
            std::size_t after = old[i]->endOffset;
            const std::size_t next = skipBlank(after, close);
            if (next < close && src_[next] == L',') {
                piece.comma = true;
                piece.gap = std::wstring(src_.substr(after, next - after));
                after = next + 1;
            }
            const std::size_t trailerEnd = sameLineComment(after, close);
            piece.trailer = std::wstring(src_.substr(after, trailerEnd - after));
            at = trailerEnd;
        }
        const std::wstring tail(src_.substr(at, close - at));
        const bool trailingComma = pieces.back().comma;
        const bool multiLine = src_.substr(from.startOffset, from.endOffset - from.startOffset).find(L'\n') !=
                               std::wstring_view::npos;
        const std::wstring indent = indentOf(src_, old.front()->startOffset);
        const std::wstring freshLead = multiLine ? newline_ + indent : std::wstring(L" ");

        const std::vector<std::size_t> matched = match(from, to, old, now);
        std::wstring out(1, src_[from.startOffset]);
        for (std::size_t j = 0; j < now.size(); ++j) {
            const bool last = j + 1 == now.size();
            const bool comma = !last || trailingComma;
            if (matched[j] == static_cast<std::size_t>(-1)) {
                out += freshLead + reindented(*now[j], indent) + (comma ? L"," : L"");
                continue;
            }
            const Piece& piece = pieces[matched[j]];
            out += piece.lead + member(*piece.node, *now[j]) + piece.gap + (comma ? L"," : L"") + piece.trailer;
        }
        out += tail;
        out += src_[close];
        return out;
    }

    std::wstring member(const ASTNode& from, const ASTNode& to) const {
        if (from.type != ASTNodeType::Property || to.type != ASTNodeType::Property) {
            return value(from, to);
        }
        const ASTNode* oldValue = from.valueNode();
        const ASTNode* newValue = to.valueNode();
        if (oldValue == nullptr || newValue == nullptr) {
            return reindented(to, indentOf(src_, from.startOffset));
        }
        return std::wstring(src_.substr(from.startOffset, oldValue->startOffset - from.startOffset)) +
               value(*oldValue, *newValue) +
               std::wstring(src_.substr(oldValue->endOffset, from.endOffset - oldValue->endOffset));
    }

    std::wstring_view src_;
    std::wstring_view tgt_;
    std::wstring newline_;
};

}  // namespace

std::optional<std::wstring> rewriteAs(std::wstring_view source, std::wstring_view target) {
    ParseResult from = parse(source);
    ParseResult to = parse(target);
    if (!from.ok() || !to.ok()) {
        return std::nullopt;
    }
    computeStructuralHashes(*from.root);
    computeStructuralHashes(*to.root);
    const Rewriter rewriter(source, target);
    return std::wstring(source.substr(0, from.root->startOffset)) + rewriter.value(*from.root, *to.root) +
           std::wstring(source.substr(from.root->endOffset));
}

}  // namespace json5
}  // namespace lex
