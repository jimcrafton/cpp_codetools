// Conflict markers and the state of a merge (git/conflicts.h).
#include <git/conflicts.h>
#include <git/client.h>
#include <git/merge.h>

#include <gtest/gtest.h>
#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

namespace fs = std::filesystem;

namespace {

const std::wstring kOne =
    L"int before;\n"
    L"<<<<<<< HEAD\n"
    L"void sync();\n"
    L"=======\n"
    L"bool sync();\n"
    L"void more();\n"
    L">>>>>>> feature\n"
    L"int after;\n";

std::wstring settled(const std::wstring& text, git::Keep what) {
    const std::vector<git::Conflict> found = git::findConflicts(text);
    if (found.empty()) {
        return L"no conflict";
    }
    const git::Replacement change = git::keep(text, found[0], what);
    return std::wstring(text).replace(change.offset, change.length, change.text);
}

std::wstring part(const std::wstring& text, const git::Conflict::Part& of) {
    return text.substr(of.offset, of.length);
}

}  // namespace

TEST(GitConflicts, SidesLabelsAndLines) {
    const std::vector<git::Conflict> found = git::findConflicts(kOne);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].firstLine, 1u);
    EXPECT_EQ(found[0].lastLine, 6u);
    EXPECT_EQ(found[0].mineLabel, L"HEAD");
    EXPECT_EQ(found[0].theirsLabel, L"feature");
    EXPECT_EQ(part(kOne, found[0].mine), L"void sync();\n");
    EXPECT_EQ(part(kOne, found[0].theirs), L"bool sync();\nvoid more();\n");
    EXPECT_EQ(found[0].theirs.line, 4u);
    EXPECT_EQ(found[0].theirs.lines, 2u);
    EXPECT_FALSE(found[0].hasBase);
    EXPECT_FALSE(found[0].unclear);
}

TEST(GitConflicts, KeepingASideTakesTheMarkersOut) {
    EXPECT_EQ(settled(kOne, git::Keep::Mine), L"int before;\nvoid sync();\nint after;\n");
    EXPECT_EQ(settled(kOne, git::Keep::Theirs), L"int before;\nbool sync();\nvoid more();\nint after;\n");
    EXPECT_EQ(settled(kOne, git::Keep::Both), L"int before;\nvoid sync();\nbool sync();\nvoid more();\nint after;\n");
}

TEST(GitConflicts, LineEndsAndTheEndOfTheFileStay) {
    const std::wstring text = L"a\r\n<<<<<<< HEAD\r\nb\r\n=======\r\nc\r\n>>>>>>> x";
    EXPECT_EQ(settled(text, git::Keep::Mine), L"a\r\nb\r\n");
    EXPECT_EQ(settled(text, git::Keep::Both), L"a\r\nb\r\nc\r\n");
    ASSERT_EQ(git::findConflicts(text).size(), 1u);
    EXPECT_EQ(git::findConflicts(text)[0].theirsLabel, L"x") << "without the \\r";
}

TEST(GitConflicts, ASideWithNothingInIt) {
    const std::wstring text = L"<<<<<<< HEAD\n=======\nnew\n>>>>>>> x\nend\n";
    EXPECT_EQ(settled(text, git::Keep::Mine), L"end\n");
    EXPECT_EQ(settled(text, git::Keep::Theirs), L"new\nend\n");
}

TEST(GitConflicts, TheTextBeforeBothChangesIsNeverKept) {
    const std::wstring text = L"<<<<<<< HEAD\nmine\n||||||| 1234567\n<<<<<<<<< deeper\nold\n>>>>>>>>> deeper\n=======\ntheirs\n>>>>>>> x\n";
    const std::vector<git::Conflict> found = git::findConflicts(text);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(found[0].hasBase);
    EXPECT_EQ(part(text, found[0].base), L"<<<<<<<<< deeper\nold\n>>>>>>>>> deeper\n");
    EXPECT_EQ(settled(text, git::Keep::Both), L"mine\ntheirs\n");
}

TEST(GitConflicts, WhatOnlyLooksLikeOne) {
    EXPECT_TRUE(git::findConflicts(L"Title\n=======\ntext\n").empty()) << "a heading";
    EXPECT_TRUE(git::findConflicts(L"<<<<<<< HEAD\na\n=======\nb\n").empty()) << "no end";
    EXPECT_TRUE(git::findConflicts(L"  <<<<<<< HEAD\na\n=======\nb\n>>>>>>> x\n").empty()) << "indented";
    EXPECT_TRUE(git::findConflicts(L"<<<<<<<<\na\n=======\nb\n>>>>>>> x\n").empty()) << "eight";
    const std::vector<git::Conflict> found = git::findConflicts(L"<<<<<<< left\nx\n<<<<<<< HEAD\na\n=======\nb\n>>>>>>> x\n");
    ASSERT_EQ(found.size(), 1u) << "the first was settled by half";
    EXPECT_EQ(found[0].firstLine, 2u);
    EXPECT_TRUE(git::hasConflicts("<<<<<<< a\n=======\n>>>>>>> b\n"));
    EXPECT_FALSE(git::hasConflicts("a << 7;\n"));
}

TEST(GitConflicts, AHeadingInASideMakesItUnclear) {
    const std::wstring text = L"<<<<<<< HEAD\nTitle\n=======\na\n=======\nb\n>>>>>>> x\n";
    const std::vector<git::Conflict> found = git::findConflicts(text);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_TRUE(found[0].unclear);
    EXPECT_THROW(git::keep(text, found[0], git::Keep::Mine), std::runtime_error);
}

TEST(GitConflicts, ComparingSaysWhatDiffersAndWhatWouldBeThereTwice) {
    git::Conflict conflict = git::findConflicts(kOne)[0];
    git::compareSides(kOne, conflict);
    EXPECT_TRUE(conflict.alike);
    ASSERT_EQ(conflict.words.size(), 2u);
    EXPECT_EQ(kOne.substr(conflict.words[0].first, conflict.words[0].second), L"void");
    EXPECT_EQ(kOne.substr(conflict.words[1].first, conflict.words[1].second), L"bool");

    const std::wstring apart = L"<<<<<<< HEAD\nvoid buildInstaller();\n=======\nint numberOfThings = 4;\n>>>>>>> x\n";
    conflict = git::findConflicts(apart)[0];
    git::compareSides(apart, conflict);
    EXPECT_FALSE(conflict.alike);
}

// A repository with a branch `feature` that changed the same line as main.
class GitMergeState : public ::testing::Test {
protected:
    void SetUp() override {
        git_ = git::findGit(build::currentEnvironment(), {});
        if (git_.empty()) {
            GTEST_SKIP() << "no git on PATH";
        }
        base_ = fs::canonical(fs::temp_directory_path()) / ("git_conflicts_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
        fs::create_directories(base_ / "repo");
        run({"init", "-q", "-b", "main", "."});
        for (const auto& [key, value] : {std::pair<const char*, const char*>{"user.name", "Test Person"}, {"user.email", "test@example.com"},
                                         {"core.autocrlf", "false"}, {"commit.gpgsign", "false"}}) {
            run({"config", key, value});
        }
        commit("int a;\n", "First");
        run({"switch", "-q", "-c", "feature"});
        commit("bool a;\n", "Make it a bool");
        run({"switch", "-q", "main"});
        commit("long a;\n", "Make it a long");
        client_ = std::make_unique<git::Client>(git_, git::findRepository(base_ / "repo").repository, base_ / "empty");
    }
    void TearDown() override {
        client_.reset();
        std::error_code ec;
        for (fs::recursive_directory_iterator it(base_, ec), end; !ec && it != end; it.increment(ec)) {
            fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, ec);
        }
        fs::remove_all(base_, ec);
    }
    int run(const std::vector<std::string>& args) {
        build::ProcessOptions options;
        options.args = {git_.u8string()};
        options.args.insert(options.args.end(), args.begin(), args.end());
        options.cwd = base_ / "repo";
        std::vector<std::string> lines;
        std::string error;
        return build::runAndCapture(options, lines, error);
    }
    void commit(const std::string& text, const std::string& message) {
        std::ofstream(base_ / "repo" / "a.cpp", std::ios::binary) << text;
        run({"add", "-A"});
        ASSERT_EQ(run({"commit", "-q", "-m", message}), 0);
    }

    fs::path git_;
    fs::path base_;
    std::unique_ptr<git::Client> client_;
};

TEST_F(GitMergeState, OfAMerge) {
    EXPECT_EQ(git::readMergeState(*client_, "main").kind, git::MergeState::Kind::None);
    EXPECT_NE(run({"merge", "feature"}), 0);
    const git::MergeState state = git::readMergeState(*client_, "main");
    EXPECT_EQ(state.kind, git::MergeState::Kind::Merge);
    EXPECT_EQ(state.mine, "main");
    EXPECT_EQ(state.mineSubject, "Make it a long");
    EXPECT_EQ(state.theirs, "feature");
    EXPECT_EQ(state.theirsSubject, "Make it a bool");
    EXPECT_EQ(state.message, "Merge branch 'feature'") << "without git's list of conflicts, which is a comment";
    EXPECT_EQ(run({"merge", "--abort"}), 0);
    EXPECT_EQ(git::readMergeState(*client_, "main").kind, git::MergeState::Kind::None);
}

// What git itself writes is read as conflicts nobody touched, wherever git draws their edges.
TEST_F(GitMergeState, GitsOwnConflictsAreAllFoundUnsettled) {
    std::mt19937 random(5);
    const auto pick = [&](std::size_t below) { return static_cast<std::size_t>(random() % below); };
    const auto write = [&](const char* name, const git::Lines& lines) {
        std::ofstream out(base_ / "repo" / name, std::ios::binary);
        for (const std::wstring& line : lines) {
            for (const wchar_t c : line) {
                out << static_cast<char>(c);
            }
            out << "\n";
        }
    };
    const auto read = [&](const char* name) {
        std::ifstream in(base_ / "repo" / name, std::ios::binary);
        std::wstring text;
        git::textOf(std::string(std::istreambuf_iterator<char>(in), {}), text);
        return text;
    };
    const git::Lines words = {L"{", L"}", L"", L"    return;", L"    call();", L"int a;", L"int b;", L"void f()"};
    const auto change = [&](git::Lines lines) {
        for (std::size_t n = 1 + pick(5); n > 0; --n) {
            const std::size_t at = pick(lines.size());
            if (pick(2) == 0) {
                lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(at), words[pick(words.size())]);
            } else {
                lines[at] += L" // " + std::to_wstring(pick(90));
            }
        }
        return lines;
    };
    std::size_t conflicts = 0;
    for (std::size_t round = 0; round < 25; ++round) {
        git::Lines base;
        for (std::size_t i = 0; i < 30; ++i) {
            base.push_back(words[pick(words.size())]);
        }
        write("base", base);
        write("mine", change(base));
        write("theirs", change(base));
        const std::wstring mine = read("mine");
        run({"merge-file", "-q", "mine", "base", "theirs"});
        const std::wstring merged = read("mine");
        const git::Merge merge = git::readMerge(mine, read("base"), read("theirs"), merged);
        std::size_t open = 0;
        for (const git::PartResult& result : merge.results) {
            open += result.settled ? 0 : 1;
        }
        const std::size_t gits = git::findConflicts(merged).size();
        EXPECT_EQ(open, gits) << round;
        conflicts += gits;
        EXPECT_EQ(git::splitLines(git::mergedText(merge, merge.results, L"mine", L"theirs")), git::splitLines(merged)) << round;
    }
    EXPECT_GT(conflicts, 10u);
}

TEST_F(GitMergeState, OfARebaseTheSidesAreSwapped) {
    run({"switch", "-q", "feature"});
    EXPECT_NE(run({"rebase", "main"}), 0);
    const git::MergeState state = git::readMergeState(*client_, "");
    EXPECT_EQ(state.kind, git::MergeState::Kind::Rebase);
    EXPECT_EQ(state.mine, "main") << "what the commits are put on";
    EXPECT_EQ(state.theirs, "feature");
    EXPECT_EQ(state.theirsSubject, "Make it a bool");
}

TEST_F(GitMergeState, OfACherryPick) {
    EXPECT_NE(run({"cherry-pick", "feature"}), 0);
    const git::MergeState state = git::readMergeState(*client_, "main");
    EXPECT_EQ(state.kind, git::MergeState::Kind::CherryPick);
    EXPECT_EQ(state.mine, "main");
    EXPECT_EQ(state.theirs.size(), 8u);
    EXPECT_EQ(state.theirsSubject, "Make it a bool");
}
