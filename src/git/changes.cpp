#include <git/changes.h>

#include <claudepanel/text_diff.h>

#include "words.h"

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <stdexcept>

#include <windows.h>

namespace git {

using claudepanel::TextDiff;

namespace {

constexpr std::size_t kContext = 3;   // lines around a change in a patch

std::vector<LineChange> changesIn(const std::vector<TextDiff::Line>& lines) {
    using Kind = TextDiff::Line::Kind;
    std::vector<LineChange> changes;
    bool open = false;
    for (const TextDiff::Line& line : lines) {
        if (line.kind == Kind::Same || line.kind == Kind::Gap) {
            open = false;
            continue;
        }
        if (!open) {
            changes.push_back({line.oldLine - 1, 0, line.newLine - 1, 0});
            open = true;
        }
        ++(line.kind == Kind::Removed ? changes.back().oldCount : changes.back().newCount);
    }
    return changes;
}

bool ended(const std::string& line) {
    return !line.empty() && line.back() == '\n';
}

std::string withoutEnd(std::string line) {
    if (ended(line)) {
        line.pop_back();
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
    }
    return line;
}

std::string endOf(const std::string& bytes) {
    std::size_t both = 0;
    std::size_t all = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (bytes[i] == '\n') {
            ++all;
            both += i > 0 && bytes[i - 1] == '\r' ? 1 : 0;
        }
    }
    return both * 2 > all ? "\r\n" : "\n";
}

// As git writes a name in a patch: quoted when it has something that would end it.
std::string patchName(const char* prefix, const std::string& path) {
    std::string out;
    bool quoted = false;
    for (const char c : path) {
        if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
            constexpr const char* kDigits = "01234567";
            const unsigned char byte = static_cast<unsigned char>(c);
            quoted = true;
            out += '\\';
            out += kDigits[(byte >> 6) & 7];
            out += kDigits[(byte >> 3) & 7];
            out += kDigits[byte & 7];
        } else {
            out += c;
        }
    }
    const std::string whole = prefix + out;
    return quoted ? "\"" + whole + "\"" : whole + (path.find(' ') != std::string::npos ? "\t" : "");
}

void addLine(std::string& patch, char mark, const std::string& line) {
    patch += mark;
    patch += line;
    if (!ended(line)) {
        patch += "\n\\ No newline at end of file\n";
    }
}

// Of two words opposite each other only the parts that differ, when they are long names: "characterOffset" and "characterCount".
void narrow(const std::wstring& a, Word& x, const std::wstring& b, Word& y) {
    constexpr std::size_t kLong = 12;
    constexpr std::size_t kSameEnds = 4;
    const std::size_t shorter = x.length < y.length ? x.length : y.length;
    if ((x.length <= kLong && y.length <= kLong) || x.space || y.space) {
        return;
    }
    // Where a part of a name starts: "Offset", "_offset".
    const auto partAt = [](const std::wstring& line, const Word& word, std::size_t at) {
        if (at == 0 || at == word.length) {
            return true;
        }
        const wchar_t last = line[word.offset + at - 1];
        const wchar_t here = line[word.offset + at];
        return (std::iswupper(here) && !std::iswupper(last)) || here == L'_' || last == L'_';
    };
    std::size_t front = 0;
    while (front < shorter && a[x.offset + front] == b[y.offset + front]) {
        ++front;
    }
    while (!partAt(a, x, front) || !partAt(b, y, front)) {
        --front;
    }
    std::size_t back = 0;
    while (back < shorter - front && a[x.offset + x.length - 1 - back] == b[y.offset + y.length - 1 - back]) {
        ++back;
    }
    while (!partAt(a, x, x.length - back) || !partAt(b, y, y.length - back)) {
        --back;
    }
    if (front + back < kSameEnds) {
        return;
    }
    for (Word* word : {&x, &y}) {
        word->offset += front;
        word->length -= front + back;
    }
}

}  // namespace

std::vector<LineChange> changesOf(const std::wstring& before, const std::wstring& after) {
    return changesIn(TextDiff::diff(before, after));
}

bool oldLineOf(const std::vector<LineChange>& changes, std::size_t line, std::size_t& oldLine) {
    oldLine = line;
    for (const LineChange& change : changes) {
        if (line < change.newFirst) {
            break;
        }
        if (line < change.newFirst + change.newCount) {
            return false;
        }
        oldLine = line - (change.newFirst + change.newCount) + change.oldFirst + change.oldCount;
    }
    return true;
}

bool textOf(const std::string& bytes, std::wstring& text) {
    text.clear();
    if (bytes.find('\0') != std::string::npos) {
        return false;
    }
    const std::size_t from = bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    const int size = static_cast<int>(bytes.size() - from);
    if (size == 0) {
        return true;
    }
    const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + from, size, nullptr, 0);
    if (length <= 0) {
        return false;
    }
    text.resize(static_cast<std::size_t>(length));
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data() + from, size, text.data(), length);
    return true;
}

bool isLfsPointer(const std::string& bytes) {
    return bytes.size() < 1024 && bytes.rfind("version https://git-lfs.github.com/spec/", 0) == 0;
}

std::vector<std::string> linesWithEnds(const std::string& bytes) {
    std::vector<std::string> lines;
    for (std::size_t from = 0; from < bytes.size();) {
        const std::size_t end = bytes.find('\n', from);
        const std::size_t to = end == std::string::npos ? bytes.size() : end + 1;
        lines.push_back(bytes.substr(from, to - from));
        from = to;
    }
    return lines;
}

std::string withLineEndsOf(const std::string& text, const std::string& like) {
    const std::string end = endOf(like);
    std::string out;
    out.reserve(text.size());
    for (const std::string& line : linesWithEnds(text)) {
        out += ended(line) ? withoutEnd(line) + end : line;
    }
    return out;
}

LineChange turnedAround(const LineChange& change) {
    return {change.newFirst, change.newCount, change.oldFirst, change.oldCount};
}

std::string withChange(const std::string& before, const std::string& after, const LineChange& change) {
    const std::vector<std::string> old = linesWithEnds(before);
    const std::vector<std::string> now = linesWithEnds(after);
    const std::string end = endOf(before);
    std::string out;
    for (std::size_t i = 0; i < change.oldFirst && i < old.size(); ++i) {
        out += old[i];
    }
    const std::size_t rest = change.oldFirst + change.oldCount;
    if (!out.empty() && !ended(out) && change.newCount > 0) {
        out += end;
    }
    for (std::size_t i = change.newFirst; i < change.newFirst + change.newCount && i < now.size(); ++i) {
        out += withoutEnd(now[i]) + (ended(now[i]) || rest < old.size() ? end : "");
    }
    for (std::size_t i = rest; i < old.size(); ++i) {
        out += old[i];
    }
    return out;
}

std::string patchFor(const std::string& path, const std::string& before, const std::string& after, LineChange change) {
    const std::vector<std::string> old = linesWithEnds(before);
    const std::vector<std::string> now = linesWithEnds(after);
    if (change.oldFirst + change.oldCount > old.size() || change.newFirst + change.newCount > now.size()) {
        throw std::runtime_error("git::patchFor: the change isn't in these texts");
    }
    // At both ends, and the line before it ends in one text only: that line changes too.
    const bool last = change.oldFirst + change.oldCount == old.size() && change.newFirst + change.newCount == now.size();
    if (last && change.oldFirst > 0 && change.newFirst > 0 && ended(old[change.oldFirst - 1]) != ended(now[change.newFirst - 1])) {
        --change.oldFirst;
        ++change.oldCount;
        --change.newFirst;
        ++change.newCount;
    }
    const std::string end = endOf(before);
    const std::size_t from = change.oldFirst > kContext ? change.oldFirst - kContext : 0;
    const std::size_t changed = change.oldFirst + change.oldCount;
    const std::size_t to = changed + kContext < old.size() ? changed + kContext : old.size();
    const std::size_t oldCount = to - from;
    const std::size_t newCount = oldCount - change.oldCount + change.newCount;
    // git counts from 1, and names the line before when there are none.
    const auto first = [from](std::size_t count) { return std::to_string(count == 0 ? from : from + 1); };
    std::string patch = "--- " + patchName("a/", path) + "\n+++ " + patchName("b/", path) + "\n@@ -" + first(oldCount) + "," +
                        std::to_string(oldCount) + " +" + first(newCount) + "," + std::to_string(newCount) + " @@\n";
    for (std::size_t i = from; i < change.oldFirst; ++i) {
        addLine(patch, ' ', old[i]);
    }
    for (std::size_t i = change.oldFirst; i < changed; ++i) {
        addLine(patch, '-', old[i]);
    }
    for (std::size_t i = change.newFirst; i < change.newFirst + change.newCount; ++i) {
        // Not the last line of what comes out: it has to end, whatever it did in `after`.
        const bool ends = ended(now[i]) || to > changed;
        addLine(patch, '+', withoutEnd(now[i]) + (ends ? end : ""));
    }
    for (std::size_t i = changed; i < to; ++i) {
        addLine(patch, ' ', old[i]);
    }
    return patch;
}

Replacement takeBack(const std::wstring& before, const std::wstring& after, const LineChange& change) {
    // Where a line starts; the text's length for the line after the last.
    const auto startOf = [](const std::wstring& text, std::size_t line) {
        std::size_t at = 0;
        for (; line > 0 && at < text.size(); --line) {
            const std::size_t end = text.find(L'\n', at);
            at = end == std::wstring::npos ? text.size() : end + 1;
        }
        return at;
    };
    const std::size_t firstEnd = after.find(L'\n');
    const bool both = firstEnd != std::wstring::npos && firstEnd > 0 && after[firstEnd - 1] == L'\r';
    const std::size_t oldStart = startOf(before, change.oldFirst);
    const std::size_t oldEnd = startOf(before, change.oldFirst + change.oldCount);
    Replacement result;
    result.offset = startOf(after, change.newFirst);
    result.length = startOf(after, change.newFirst + change.newCount) - result.offset;
    for (std::size_t i = oldStart; i < oldEnd; ++i) {
        if (before[i] == L'\r' && i + 1 < before.size() && before[i + 1] == L'\n') {
            continue;
        }
        if (before[i] == L'\n' && both) {
            result.text += L'\r';
        }
        result.text += before[i];
    }
    const bool atEnd = result.offset + result.length == after.size();
    if (atEnd && result.offset > 0) {
        if (!result.text.empty() && after[result.offset - 1] != L'\n') {
            result.text = (both ? L"\r\n" : L"\n") + result.text;   // the line above had no end
        } else if (result.text.empty() && result.length > 0 && oldStart > 0 && before[oldStart - 1] != L'\n') {
            // Nor had it in the old text, and it is the last again.
            const std::size_t end = result.offset > 1 && after[result.offset - 2] == L'\r' ? 2 : 1;
            result.offset -= end;
            result.length += end;
        }
    }
    return result;
}

std::vector<Word> wordsOf(const std::wstring& line) {
    enum class Class { Other, Letters, Space };
    const auto classOf = [](wchar_t c) { return std::iswalnum(c) || c == L'_' || c >= 0x80 ? Class::Letters : std::iswspace(c) ? Class::Space : Class::Other; };
    std::vector<Word> words;
    for (std::size_t i = 0; i < line.size();) {
        const Class what = classOf(line[i]);
        std::size_t end = i + 1;
        while (what != Class::Other && end < line.size() && classOf(line[end]) == what) {
            ++end;
        }
        words.push_back({i, end - i, what == Class::Space, what == Class::Letters});
        i = end;
    }
    return words;
}

WordChanges wordChanges(const std::wstring& before, const std::wstring& after, bool indentation) {
    constexpr std::size_t kLargestTable = 1000000;   // words of one line times the other's
    constexpr std::size_t kLeastSame = 4;            // a part this small of the longer line isn't worth telling apart
    std::vector<Word> a = wordsOf(before);
    std::vector<Word> b = wordsOf(after);
    if (!indentation) {
        for (std::vector<Word>* words : {&a, &b}) {
            if (!words->empty() && words->front().space) {
                words->erase(words->begin());
            }
        }
    }
    const auto same = [&](std::size_t i, std::size_t j) {
        return a[i].length == b[j].length && before.compare(a[i].offset, a[i].length, after, b[j].offset, b[j].length) == 0;
    };
    std::size_t front = 0;
    while (front < a.size() && front < b.size() && same(front, front)) {
        ++front;
    }
    std::size_t back = 0;
    while (back < a.size() - front && back < b.size() - front && same(a.size() - 1 - back, b.size() - 1 - back)) {
        ++back;
    }
    const std::size_t oldCount = a.size() - front - back;
    const std::size_t newCount = b.size() - front - back;
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (std::size_t i = 0; i < front; ++i) {
        pairs.emplace_back(i, i);
    }
    if (oldCount * newCount <= kLargestTable) {
        for (const auto& [i, j] : heaviest<std::uint32_t>(oldCount, newCount, [&](std::size_t i, std::size_t j) -> std::uint32_t {
                 constexpr std::uint32_t kWord = 10;   // a space is only worth keeping when no word is lost for it
                 return !same(front + i, front + j) ? 0 : a[front + i].space ? 1 : kWord;
             })) {
            pairs.emplace_back(front + i, front + j);
        }
    }
    for (std::size_t i = 0; i < back; ++i) {
        pairs.emplace_back(a.size() - back + i, b.size() - back + i);
    }

    WordChanges changes;
    const auto add = [](std::vector<std::pair<std::size_t, std::size_t>>& parts, const Word& word) {
        if (word.length == 0) {
            return;
        }
        if (!parts.empty() && parts.back().first + parts.back().second == word.offset) {
            parts.back().second += word.length;
        } else {
            parts.emplace_back(word.offset, word.length);
        }
    };
    std::size_t kept = 0;   // characters, without spaces
    std::size_t i = 0;
    std::size_t j = 0;
    pairs.emplace_back(a.size(), b.size());
    for (const auto& [x, y] : pairs) {
        if (x == i + 1 && y == j + 1) {
            narrow(before, a[i], after, b[j]);
        }
        for (; i < x; ++i) {
            add(changes.before, a[i]);
        }
        for (; j < y; ++j) {
            add(changes.after, b[j]);
        }
        kept += x < a.size() && !a[x].space ? a[x].length : 0;
        i = x + 1;
        j = y + 1;
    }
    std::size_t longer = 0;
    for (const std::vector<Word>* words : {&a, &b}) {
        std::size_t length = 0;
        for (const Word& word : *words) {
            length += word.space ? 0 : word.length;
        }
        longer = length > longer ? length : longer;
    }
    if (kept * kLeastSame < longer) {
        return {};
    }
    return changes;
}

namespace {

// Lines as one, a space between them.
struct JoinedLines {
    explicit JoinedLines(const std::vector<std::wstring>& lines) {
        for (const std::wstring& line : lines) {
            const std::size_t from = line.find_first_not_of(L" \t");
            const std::size_t to = line.find_last_not_of(L" \t");
            if (from != std::wstring::npos && !text.empty()) {
                text += L' ';
            }
            starts.push_back(text.size());
            indents.push_back(from == std::wstring::npos ? 0 : from);
            text += from == std::wstring::npos ? std::wstring() : line.substr(from, to - from + 1);
        }
    }

    // Parts of the text as parts of the lines, without the spaces around them.
    std::vector<std::vector<std::pair<std::size_t, std::size_t>>> split(const std::vector<std::pair<std::size_t, std::size_t>>& parts) const {
        std::vector<std::vector<std::pair<std::size_t, std::size_t>>> lines(starts.size());
        for (const auto& [offset, length] : parts) {
            for (std::size_t i = 0; i < starts.size(); ++i) {
                const std::size_t end = i + 1 < starts.size() ? starts[i + 1] : text.size();
                std::size_t from = offset > starts[i] ? offset : starts[i];
                std::size_t to = offset + length < end ? offset + length : end;
                while (from < to && (text[from] == L' ' || text[from] == L'\t')) {
                    ++from;
                }
                while (from < to && (text[to - 1] == L' ' || text[to - 1] == L'\t')) {
                    --to;
                }
                if (from < to) {
                    lines[i].emplace_back(from - starts[i] + indents[i], to - from);
                }
            }
        }
        return lines;
    }

    std::wstring text;
    std::vector<std::size_t> starts;
    std::vector<std::size_t> indents;
};

}  // namespace

LinesWordChanges wordChanges(const std::vector<std::wstring>& before, const std::vector<std::wstring>& after) {
    const JoinedLines old(before);
    const JoinedLines now(after);
    const WordChanges changes = wordChanges(old.text, now.text);
    return {old.split(changes.before), now.split(changes.after)};
}

}  // namespace git
