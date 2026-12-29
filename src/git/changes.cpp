#include <git/changes.h>

#include <claudepanel/text_diff.h>

#include <algorithm>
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

std::vector<std::pair<std::size_t, std::size_t>> wordsOf(const std::wstring& line) {
    std::vector<std::pair<std::size_t, std::size_t>> words;
    const auto kindOf = [](wchar_t c) { return std::iswalnum(c) || c == L'_' || c >= 0x80 ? 1 : std::iswspace(c) ? 2 : 0; };
    for (std::size_t i = 0; i < line.size();) {
        const int kind = kindOf(line[i]);
        std::size_t end = i + 1;
        while (kind != 0 && end < line.size() && kindOf(line[end]) == kind) {
            ++end;
        }
        words.emplace_back(i, end - i);
        i = end;
    }
    return words;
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

WordChanges wordChanges(const std::wstring& before, const std::wstring& after) {
    using Kind = TextDiff::Line::Kind;
    const auto a = wordsOf(before);
    const auto b = wordsOf(after);
    const auto asLines = [](const std::wstring& line, const std::vector<std::pair<std::size_t, std::size_t>>& words) {
        std::wstring out;
        for (const auto& [at, length] : words) {
            out += line.substr(at, length) + L"\n";
        }
        return out;
    };
    WordChanges changes;
    std::size_t same = 0;
    std::size_t i = 0;
    std::size_t j = 0;
    const auto add = [](std::vector<std::pair<std::size_t, std::size_t>>& parts, const std::pair<std::size_t, std::size_t>& word) {
        if (!parts.empty() && parts.back().first + parts.back().second == word.first) {
            parts.back().second += word.second;
        } else {
            parts.push_back(word);
        }
    };
    for (const TextDiff::Line& line : TextDiff::diff(asLines(before, a), asLines(after, b))) {
        if (line.kind == Kind::Removed) {
            add(changes.before, a[i++]);
        } else if (line.kind == Kind::Added) {
            add(changes.after, b[j++]);
        } else {
            same += std::iswspace(before[a[i].first]) ? 0 : a[i].second;
            ++i;
            ++j;
        }
    }
    const std::size_t longer = before.size() > after.size() ? before.size() : after.size();
    if (same * 4 < longer) {
        return {};
    }
    return changes;
}

}  // namespace git
