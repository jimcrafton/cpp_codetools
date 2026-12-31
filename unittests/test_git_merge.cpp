// The three versions of a merge line by line (git/merge.h).
#include <git/conflicts.h>
#include <git/merge.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <string>

namespace {

using Kind = git::MergePart::Kind;
using Side = git::MergeSide;

const std::wstring kBase = L"one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n";

std::wstring with(std::wstring text, const std::wstring& what, const std::wstring& by) {
    return text.replace(text.find(what), what.size(), by);
}

std::wstring conflict(const std::wstring& mine, const std::wstring& theirs) {
    return L"<<<<<<< HEAD\n" + mine + L"=======\n" + theirs + L">>>>>>> feature\n";
}

std::string kinds(const git::Merge& merge) {
    std::string out;
    for (const git::MergePart& part : merge.parts) {
        out += part.kind == Kind::Same ? '.' : part.kind == Kind::Mine ? 'm' : part.kind == Kind::Theirs ? 't' : part.kind == Kind::Both ? 'b' : 'C';
    }
    return out;
}

std::wstring saved(const git::Merge& merge) {
    return git::mergedText(merge, merge.results, L"HEAD", L"feature");
}

std::size_t firstConflict(const git::Merge& merge) {
    std::size_t at = 0;
    while (merge.parts.at(at).kind != Kind::Conflict) {
        ++at;
    }
    return at;
}

}  // namespace

TEST(GitMerge, PartsSayWhoChangedWhat) {
    const std::wstring mine = with(with(with(kBase, L"two", L"TWO"), L"five", L"mine"), L"ten", L"same");
    const std::wstring theirs = with(with(with(kBase, L"eight\n", L""), L"five", L"theirs"), L"ten", L"same");
    const std::wstring git = with(with(with(with(kBase, L"two", L"TWO"), L"five\n", conflict(L"mine\n", L"theirs\n")), L"eight\n", L""), L"ten", L"same");
    const git::Merge merge = git::readMerge(mine, kBase, theirs, git);
    EXPECT_EQ(kinds(merge), ".m.C.t.b");
    const std::size_t at = firstConflict(merge);
    EXPECT_EQ(merge.linesOf(at, Side::Mine), git::Lines{L"mine"});
    EXPECT_EQ(merge.linesOf(at, Side::Base), git::Lines{L"five"});
    EXPECT_FALSE(merge.results[at].settled);
    for (const git::PartResult& result : merge.results) {
        EXPECT_FALSE(result.edited);
    }
    EXPECT_EQ(saved(merge), git) << "saved as it was";
}

TEST(GitMerge, TouchingChangesAreAConflictAndNearOnesAreOne) {
    EXPECT_EQ(kinds(git::readMerge(with(kBase, L"two", L"a"), kBase, with(kBase, L"three", L"b"), L"")), ".C.");
    EXPECT_EQ(kinds(git::readMerge(with(kBase, L"two", L"a"), kBase, with(kBase, L"four", L"b"), L"")), ".m.t.");
    const std::wstring mine = with(with(kBase, L"two", L"a"), L"five", L"b");
    const std::wstring theirs = with(with(kBase, L"two", L"c"), L"five", L"d");
    const git::Merge merge = git::readMerge(mine, kBase, theirs, L"");
    EXPECT_EQ(kinds(merge), ".C.");
    EXPECT_EQ(merge.linesOf(1, Side::Mine), (git::Lines{L"a", L"three", L"four", L"b"}));
}

TEST(GitMerge, TwoNewFilesConflictOnlyWhereTheyDiffer) {
    const git::Merge merge = git::readMerge(L"a\nb\n1\n2\n3\n4\nx\n", L"", L"a\nc\n1\n2\n3\n4\ny\n", L"");
    EXPECT_EQ(kinds(merge), "bCbC");
}

TEST(GitMerge, WhatWasSettledBeforeIsKnownAgain) {
    const std::wstring mine = with(kBase, L"five", L"int mine = 1;");
    const std::wstring theirs = with(kBase, L"five", L"int theirs = 1;");
    const auto read = [&](const std::wstring& there) {
        const git::Merge merge = git::readMerge(mine, kBase, theirs, with(kBase, L"five\n", there));
        EXPECT_EQ(saved(merge), with(kBase, L"five\n", there));
        return merge.results[firstConflict(merge)];
    };
    EXPECT_EQ(read(L"int mine = 1;\n").picks, (std::vector<git::MergePick>{{Side::Mine, 0}}));
    EXPECT_EQ(read(L"int theirs = 1;\nint mine = 1;\n").picks, (std::vector<git::MergePick>{{Side::Theirs, 0}, {Side::Mine, 0}}));
    const git::PartResult nothing = read(L"");
    EXPECT_TRUE(nothing.settled && nothing.picks.empty() && !nothing.edited);
    const git::PartResult typed = read(L"int both = 2;\n");
    EXPECT_TRUE(typed.settled && typed.edited);
    EXPECT_EQ(typed.lines, git::Lines{L"int both = 2;"});
}

TEST(GitMerge, HalfOfAConflictSettledByHandStaysAsItIs) {
    const std::wstring mine = with(kBase, L"five\n", L"m1\nm2\n");
    const std::wstring theirs = with(kBase, L"five\n", L"t1\nt2\n");
    const std::wstring text = with(kBase, L"five\n", conflict(L"m1 changed\nm2\n", L"t1\nt2\n"));
    const git::Merge merge = git::readMerge(mine, kBase, theirs, text);
    const git::PartResult& result = merge.results[firstConflict(merge)];
    EXPECT_TRUE(result.edited);
    EXPECT_TRUE(git::hasMarkers(result.lines));
    EXPECT_EQ(saved(merge), text);
}

TEST(GitMerge, LinesTypedNextToAConflictLeaveItOpen) {
    const std::wstring mine = with(kBase, L"five", L"mine");
    const std::wstring theirs = with(kBase, L"five", L"theirs");
    for (const std::wstring& there : {L"above\n" + conflict(L"mine\n", L"theirs\n"), conflict(L"mine\n", L"theirs\n") + L"below\n"}) {
        const std::wstring text = with(kBase, L"five\n", there);
        const git::Merge merge = git::readMerge(mine, kBase, theirs, text);
        EXPECT_FALSE(merge.results[firstConflict(merge)].settled);
        EXPECT_EQ(saved(merge), text);
    }
}

TEST(GitMerge, AWiderConflictThanOursAndTheOldTextInIt) {
    const std::wstring mine = with(kBase, L"five", L"mine");
    const std::wstring theirs = with(kBase, L"five", L"theirs");
    const std::wstring wide = with(kBase, L"four\nfive\n", conflict(L"four\nmine\n", L"four\ntheirs\n"));
    const git::Merge merge = git::readMerge(mine, kBase, theirs, wide);
    EXPECT_FALSE(merge.results[firstConflict(merge)].settled);
    EXPECT_EQ(saved(merge), wide);

    const std::wstring withBase = with(kBase, L"five\n", L"<<<<<<< HEAD\nmine\n||||||| 1234567\nfive\n=======\ntheirs\n>>>>>>> feature\n");
    const git::Merge three = git::readMerge(mine, kBase, theirs, withBase);
    EXPECT_FALSE(three.results[firstConflict(three)].settled);
}

TEST(GitMerge, AOneSidedChangeTakenOutBefore) {
    const std::wstring mine = with(kBase, L"two\n", L"");
    const git::Merge merge = git::readMerge(mine, kBase, with(kBase, L"nine", L"9"), with(kBase, L"nine", L"9"));
    ASSERT_EQ(kinds(merge), ".m.t.");
    EXPECT_FALSE(merge.results[1].taken);
    EXPECT_TRUE(merge.results[3].taken);
}

TEST(GitMerge, LineEndsAndAMissingLastBreak) {
    const git::Merge merge = git::readMerge(L"a\r\nmine", L"a\r\nb", L"a\r\ntheirs", L"a\r\n<<<<<<< HEAD\r\nmine\r\n=======\r\ntheirs\r\n>>>>>>> feature");
    EXPECT_EQ(kinds(merge), ".C");
    EXPECT_FALSE(merge.results[1].settled);
    EXPECT_FALSE(merge.endsWithBreak);
    EXPECT_EQ(saved(merge), L"a\n<<<<<<< HEAD\nmine\n=======\ntheirs\n>>>>>>> feature");
}

TEST(GitMerge, PicksKeepTheOrderOfTheirSide) {
    std::vector<git::MergePick> picks;
    git::addPick(picks, {Side::Theirs, 1});
    git::addPick(picks, {Side::Mine, 2});
    git::addPick(picks, {Side::Mine, 0});
    git::addPick(picks, {Side::Theirs, 0});
    git::addPick(picks, {Side::Mine, 1});
    EXPECT_EQ(picks, (std::vector<git::MergePick>{{Side::Theirs, 0}, {Side::Theirs, 1}, {Side::Mine, 0}, {Side::Mine, 1}, {Side::Mine, 2}}));
}

TEST(GitMerge, PanesHaveARowForEachOfTheOthers) {
    const std::wstring mine = with(with(kBase, L"two\n", L""), L"five\n", L"int mine;\nmore\n");
    const std::wstring theirs = with(kBase, L"five\n", L"int theirs;\n");
    const git::Merge merge = git::readMerge(mine, kBase, theirs, L"");
    ASSERT_EQ(kinds(merge), ".m.C.");
    const git::MergePane a = git::paneOf(merge, Side::Mine, false);
    const git::MergePane b = git::paneOf(merge, Side::Theirs, false);
    ASSERT_EQ(a.rows.size(), b.rows.size());
    EXPECT_EQ(a.firstRow, b.firstRow);
    EXPECT_EQ(a.rows[a.firstRow[1]].kind, git::MergePane::RowKind::Gone);
    EXPECT_EQ(b.rows[b.firstRow[1]].number, 2u) << "theirs still has it";
    EXPECT_EQ(a.rows[a.firstRow[3]].kind, git::MergePane::RowKind::Head);
    EXPECT_EQ(b.rows[b.firstRow[3] + 2].kind, git::MergePane::RowKind::Filler);
    EXPECT_EQ(git::paneOf(merge, Side::Base, true).rows.size(), git::paneOf(merge, Side::Mine, true).rows.size());
}

TEST(GitMerge, TheWordsASideChanged) {
    const std::wstring base = L"int tool; // compiler | bobc\n";
    const git::Merge merge = git::readMerge(L"int tool; // compiler | bobc | winstaller\n", base, L"int tool; // compiler | bobc | clang\n", L"");
    const git::MergePane pane = git::paneOf(merge, Side::Mine, false);
    ASSERT_FALSE(pane.words.empty());
    EXPECT_NE(pane.text.substr(pane.words.front().first, pane.words.front().second + 12).find(L"winstaller"), std::wstring::npos);
    EXPECT_TRUE(git::pickedTwice(merge, 0, {{Side::Mine, 0}, {Side::Theirs, 0}}));
    EXPECT_FALSE(git::pickedTwice(merge, 0, {{Side::Mine, 0}}));
}

// Whatever the file has in it, saving it again changes nothing, and the parts cover all three versions.
TEST(GitMerge, NothingIsLostWhateverTheTextIs) {
    std::mt19937 random(7);
    const auto pick = [&](std::size_t below) { return static_cast<std::size_t>(random() % below); };
    const auto change = [&](git::Lines lines, std::size_t times) {
        for (std::size_t n = 0; n < times; ++n) {
            const std::size_t at = pick(lines.size() + 1);
            const std::size_t what = pick(3);
            if (what == 0 || at == lines.size()) {
                lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at), std::wstring(1, static_cast<wchar_t>(L'a' + pick(8))));
            } else if (what == 1) {
                lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(at));
            } else {
                lines[at] = std::wstring(1, static_cast<wchar_t>(L'p' + pick(8)));
            }
        }
        return lines;
    };
    const auto text = [](const git::Lines& lines) {
        std::wstring out;
        for (const std::wstring& line : lines) {
            out += line + L"\n";
        }
        return out;
    };
    for (std::size_t round = 0; round < 1500; ++round) {
        git::Lines base;
        for (std::size_t i = pick(25); i > 0; --i) {
            base.push_back(std::wstring(1, static_cast<wchar_t>(L'a' + pick(6))));
        }
        const git::Lines mine = change(base, pick(6));
        const git::Lines theirs = change(base, pick(6));
        const git::Merge fresh = git::readMerge(text(mine), text(base), text(theirs), L"");
        std::vector<git::PartResult> untouched(fresh.parts.size());
        std::size_t open = 0;
        for (std::size_t i = 0; i < fresh.parts.size(); ++i) {
            untouched[i].settled = fresh.parts[i].kind != Kind::Conflict;
            untouched[i].lines = fresh.byItself(i);
            open += untouched[i].settled ? 0 : 1;
        }
        const std::wstring merged = git::mergedText(fresh, untouched, L"HEAD", L"feature");
        const git::Merge again = git::readMerge(text(mine), text(base), text(theirs), merged);
        ASSERT_EQ(saved(again), merged) << round;
        std::size_t left = 0;
        for (const git::PartResult& result : again.results) {
            left += result.settled ? 0 : 1;
        }
        ASSERT_EQ(left, open) << round;
        const std::wstring edited = text(change(git::splitLines(merged), 1 + pick(4)));
        const git::Merge after = git::readMerge(text(mine), text(base), text(theirs), edited);
        ASSERT_EQ(saved(after), edited) << round;
        ASSERT_EQ(after.parts.size(), after.results.size());
        if (!after.parts.empty() && !(mine.empty() && theirs.empty() && base.empty())) {
            ASSERT_EQ(after.parts.back().mine.end(), mine.size());
            ASSERT_EQ(after.parts.back().base.end(), base.size());
            ASSERT_EQ(after.parts.back().theirs.end(), theirs.size());
        }
    }
}

// Without git: a host's file and the copy here.
TEST(GitMerge, ThreeVersionsMergeAsGitWouldLeaveTheFile) {
    const std::wstring mine = with(with(kBase, L"two", L"my two"), L"nine", L"my nine");
    const std::wstring theirs = with(with(kBase, L"five", L"their five"), L"nine", L"their nine");
    const std::wstring merged = git::mergedText(mine, kBase, theirs, L"here", L"Dev box");
    EXPECT_EQ(merged, with(with(with(kBase, L"two", L"my two"), L"five", L"their five"), L"nine\n",
                           L"<<<<<<< here\nmy nine\n=======\ntheir nine\n>>>>>>> Dev box\n"));
    const git::Merge read = git::readMerge(mine, kBase, theirs, merged);
    EXPECT_EQ(std::count_if(read.parts.begin(), read.parts.end(), [](const git::MergePart& part) { return part.kind == Kind::Conflict; }), 1);
    EXPECT_FALSE(read.results[firstConflict(read)].settled);
    EXPECT_EQ(git::mergedText(L"a\nb", L"a\nb", L"c\nb", L"x", L"y"), L"c\nb") << "no line end is added";
    EXPECT_EQ(git::mergedText(L"a\n", L"", L"b\n", L"x", L"y"), L"<<<<<<< x\na\n=======\nb\n>>>>>>> y\n");
}
