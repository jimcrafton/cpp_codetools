// TextDiff: a minimal line diff (checked against an LCS table on random texts), shown as hunks with gaps.

#include <claudepanel/text_diff.h>

#include <gtest/gtest.h>

#include <random>

using claudepanel::TextDiff;
using Kind = TextDiff::Line::Kind;

namespace {

// "=a -b +c ~2" for a line list.
std::string shape(const std::vector<TextDiff::Line>& lines) {
    std::string out;
    for (const TextDiff::Line& l : lines) {
        if (!out.empty()) {
            out += ' ';
        }
        switch (l.kind) {
        case Kind::Same: out += '='; break;
        case Kind::Added: out += '+'; break;
        case Kind::Removed: out += '-'; break;
        case Kind::Gap: out += '~' + std::to_string(l.skipped); continue;
        }
        for (wchar_t c : l.text) {
            out += static_cast<char>(c);   // the tests use ASCII
        }
    }
    return out;
}

std::wstring join(const std::vector<std::wstring>& lines) {
    std::wstring text;
    for (const std::wstring& l : lines) {
        text += l + L"\n";
    }
    return text;
}

std::size_t lcs(const std::vector<std::wstring>& a, const std::vector<std::wstring>& b) {
    std::vector<std::vector<std::size_t>> t(a.size() + 1, std::vector<std::size_t>(b.size() + 1, 0));
    for (std::size_t i = 1; i <= a.size(); ++i) {
        for (std::size_t j = 1; j <= b.size(); ++j) {
            t[i][j] = a[i - 1] == b[j - 1] ? t[i - 1][j - 1] + 1 : std::max(t[i - 1][j], t[i][j - 1]);
        }
    }
    return t[a.size()][b.size()];
}

}  // namespace

TEST(ClaudeTextDiff, ChangedLinesBetweenTheSameOnes) {
    EXPECT_EQ(shape(TextDiff::diff(L"a\nb\nc\n", L"a\nB\nc\nd\n")), "=a -b +B =c +d");
    EXPECT_EQ(shape(TextDiff::diff(L"", L"x\n")), "+x");
    EXPECT_EQ(shape(TextDiff::diff(L"x", L"")), "-x");
    EXPECT_EQ(shape(TextDiff::diff(L"a\r\nb\r\n", L"a\nb\n")), "=a =b") << "line ends are not a change";
    const std::vector<TextDiff::Line> lines = TextDiff::diff(L"a\nb\nc\n", L"a\nc\nC\n");
    ASSERT_EQ(shape(lines), "=a -b =c +C");
    EXPECT_EQ(lines[1].oldLine, 2u);
    EXPECT_EQ(lines[1].newLine, 2u);
    EXPECT_EQ(lines[3].oldLine, 4u);
    EXPECT_EQ(lines[3].newLine, 3u);
    EXPECT_EQ(TextDiff::firstChange(lines), 2u);
    EXPECT_EQ(TextDiff::firstChange(TextDiff::diff(L"a\n", L"a\n")), 0u);
}

TEST(ClaudeTextDiff, HunksKeepContextAndFoldTheRest) {
    std::wstring before;
    for (int i = 1; i <= 20; ++i) {
        before += std::to_wstring(i) + L"\n";
    }
    std::wstring after = before;
    after.replace(after.find(L"\n10\n") + 1, 2, L"ten");
    const std::vector<TextDiff::Line> h = TextDiff::hunks(before, after, 2);
    EXPECT_EQ(shape(h), "~7 =8 =9 -10 +ten =11 =12 ~8");
    EXPECT_EQ(h.front().newLine, 8u);
    EXPECT_EQ(h.back().oldLine, 21u);
    EXPECT_EQ(TextDiff::count(h, Kind::Added), 1u);
    EXPECT_EQ(shape(TextDiff::hunks(before, before)), "~20");
}

TEST(ClaudeTextDiff, RandomTextsGiveAMinimalDiffThatRebuildsBoth) {
    std::mt19937 random(1234);
    for (int round = 0; round < 500; ++round) {
        std::vector<std::wstring> a;
        std::vector<std::wstring> b;
        const auto fill = [&random](std::vector<std::wstring>& lines) {
            const int n = static_cast<int>(random() % 12);
            for (int i = 0; i < n; ++i) {
                lines.push_back(std::wstring(1, static_cast<wchar_t>(L'a' + random() % 4)));
            }
        };
        fill(a);
        fill(b);
        const std::vector<TextDiff::Line> lines = TextDiff::diff(join(a), join(b));
        std::vector<std::wstring> oldSide;
        std::vector<std::wstring> newSide;
        for (const TextDiff::Line& l : lines) {
            if (l.kind != Kind::Added) {
                oldSide.push_back(l.text);
            }
            if (l.kind != Kind::Removed) {
                newSide.push_back(l.text);
            }
        }
        ASSERT_EQ(oldSide, a) << round;
        ASSERT_EQ(newSide, b) << round;
        ASSERT_EQ(TextDiff::count(lines, Kind::Same), lcs(a, b)) << "not minimal, round " << round << ": " << shape(lines);
    }
}

TEST(ClaudeTextDiff, AnEditPastTheLimitIsAllRemovedThenAllAdded) {
    std::wstring before;
    std::wstring after;
    for (std::size_t i = 0; i < TextDiff::kMaxEditDistance; ++i) {
        before += L"old" + std::to_wstring(i) + L"\n";
        after += L"new" + std::to_wstring(i) + L"\n";
    }
    const std::vector<TextDiff::Line> lines = TextDiff::diff(L"top\n" + before + L"end\n", L"top\n" + after + L"end\n");
    EXPECT_EQ(TextDiff::count(lines, Kind::Removed), TextDiff::kMaxEditDistance);
    EXPECT_EQ(TextDiff::count(lines, Kind::Added), TextDiff::kMaxEditDistance);
    EXPECT_EQ(lines[1].kind, Kind::Removed);
    EXPECT_EQ(lines[1 + TextDiff::kMaxEditDistance].kind, Kind::Added);
    EXPECT_EQ(lines.back().text, L"end");
}
