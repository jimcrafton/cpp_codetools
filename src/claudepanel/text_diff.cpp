#include <claudepanel/text_diff.h>

#include <algorithm>

namespace claudepanel {

using Line = TextDiff::Line;
using Kind = TextDiff::Line::Kind;

std::vector<std::wstring> TextDiff::splitLines(const std::wstring& text) {
    std::vector<std::wstring> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find(L'\n', start);
        const std::size_t next = end == std::wstring::npos ? text.size() : end + 1;
        if (end == std::wstring::npos) {
            end = text.size();
        }
        if (end > start && text[end - 1] == L'\r') {
            --end;
        }
        lines.push_back(text.substr(start, end - start));
        start = next;
    }
    return lines;
}

namespace {

// Myers' greedy diff of a[from..] and b[from..] up to aEnd / bEnd, appended to `out` (no line numbers yet).
// False when the edit distance passes the limit.
bool myers(const std::vector<std::wstring>& a, const std::vector<std::wstring>& b, std::size_t aFrom, std::size_t aEnd,
           std::size_t bFrom, std::size_t bEnd, std::size_t limit, std::vector<Line>& out) {
    const long long n = static_cast<long long>(aEnd - aFrom);
    const long long m = static_cast<long long>(bEnd - bFrom);
    const auto same = [&](long long x, long long y) { return a[aFrom + x] == b[bFrom + y]; };
    // trace[d][k + d]: the furthest x on diagonal k after d edits.
    std::vector<std::vector<long long>> trace;
    long long found = -1;
    for (long long d = 0; d <= n + m && d <= static_cast<long long>(limit); ++d) {
        std::vector<long long> v(static_cast<std::size_t>(2 * d + 1));
        for (long long k = -d; k <= d; k += 2) {
            long long x = 0;
            if (d == 0) {
                x = 0;
            } else {
                const std::vector<long long>& prev = trace.back();
                const auto at = [&prev, d](long long kk) { return prev[static_cast<std::size_t>(kk + d - 1)]; };
                if (k == -d || (k != d && at(k - 1) < at(k + 1))) {
                    x = at(k + 1);       // down: a line of b inserted
                } else {
                    x = at(k - 1) + 1;   // right: a line of a removed
                }
            }
            long long y = x - k;
            while (x < n && y < m && same(x, y)) {
                ++x;
                ++y;
            }
            v[static_cast<std::size_t>(k + d)] = x;
            if (x >= n && y >= m) {
                found = d;
            }
        }
        trace.push_back(std::move(v));
        if (found >= 0) {
            break;
        }
    }
    if (found < 0) {
        return false;
    }
    std::vector<Line> reversed;
    long long x = n;
    long long y = m;
    for (long long d = found; d > 0; --d) {
        const std::vector<long long>& prev = trace[static_cast<std::size_t>(d - 1)];
        const auto at = [&prev, d](long long kk) { return prev[static_cast<std::size_t>(kk + d - 1)]; };
        const long long k = x - y;
        const bool down = k == -d || (k != d && at(k - 1) < at(k + 1));
        const long long prevK = down ? k + 1 : k - 1;
        const long long prevX = at(prevK);
        const long long prevY = prevX - prevK;
        const long long moveX = down ? prevX : prevX + 1;
        while (x > moveX) {
            reversed.push_back(Line{Kind::Same, a[aFrom + x - 1]});
            --x;
            --y;
        }
        if (down) {
            reversed.push_back(Line{Kind::Added, b[bFrom + prevY]});
        } else {
            reversed.push_back(Line{Kind::Removed, a[aFrom + prevX]});
        }
        x = prevX;
        y = prevY;
    }
    while (x > 0) {
        reversed.push_back(Line{Kind::Same, a[aFrom + x - 1]});
        --x;
    }
    out.insert(out.end(), reversed.rbegin(), reversed.rend());
    return true;
}

}  // namespace

std::vector<Line> TextDiff::diff(const std::wstring& before, const std::wstring& after) {
    const std::vector<std::wstring> a = splitLines(before);
    const std::vector<std::wstring> b = splitLines(after);
    std::size_t prefix = 0;
    while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix]) {
        ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < a.size() - prefix && suffix < b.size() - prefix && a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
        ++suffix;
    }
    std::vector<Line> lines;
    for (std::size_t i = 0; i < prefix; ++i) {
        lines.push_back(Line{Kind::Same, a[i]});
    }
    if (!myers(a, b, prefix, a.size() - suffix, prefix, b.size() - suffix, kMaxEditDistance, lines)) {
        for (std::size_t i = prefix; i < a.size() - suffix; ++i) {
            lines.push_back(Line{Kind::Removed, a[i]});
        }
        for (std::size_t i = prefix; i < b.size() - suffix; ++i) {
            lines.push_back(Line{Kind::Added, b[i]});
        }
    }
    for (std::size_t i = a.size() - suffix; i < a.size(); ++i) {
        lines.push_back(Line{Kind::Same, a[i]});
    }
    std::size_t oldLine = 1;
    std::size_t newLine = 1;
    for (Line& line : lines) {
        line.oldLine = oldLine;
        line.newLine = newLine;
        if (line.kind != Kind::Added) {
            ++oldLine;
        }
        if (line.kind != Kind::Removed) {
            ++newLine;
        }
    }
    return lines;
}

std::vector<Line> TextDiff::hunks(const std::wstring& before, const std::wstring& after, std::size_t context) {
    const std::vector<Line> all = diff(before, after);
    std::vector<bool> keep(all.size(), false);
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (all[i].kind != Kind::Same) {
            const std::size_t from = i > context ? i - context : 0;
            const std::size_t to = std::min(all.size(), i + context + 1);
            std::fill(keep.begin() + static_cast<std::ptrdiff_t>(from), keep.begin() + static_cast<std::ptrdiff_t>(to), true);
        }
    }
    std::vector<Line> out;
    for (std::size_t i = 0; i < all.size();) {
        if (keep[i]) {
            out.push_back(all[i]);
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < all.size() && !keep[end]) {
            ++end;
        }
        Line gap;
        gap.kind = Kind::Gap;
        gap.skipped = end - i;
        gap.oldLine = end < all.size() ? all[end].oldLine : all[end - 1].oldLine + 1;
        gap.newLine = end < all.size() ? all[end].newLine : all[end - 1].newLine + 1;
        out.push_back(gap);
        i = end;
    }
    return out;
}

std::size_t TextDiff::count(const std::vector<Line>& lines, Kind kind) {
    return static_cast<std::size_t>(std::count_if(lines.begin(), lines.end(), [kind](const Line& l) { return l.kind == kind; }));
}

std::size_t TextDiff::firstChange(const std::vector<Line>& lines) {
    for (const Line& line : lines) {
        if (line.kind == Kind::Added || line.kind == Kind::Removed) {
            return line.newLine;
        }
    }
    return 0;
}

}  // namespace claudepanel
