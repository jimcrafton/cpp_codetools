// The git library: parsers, patches, and what the IDE's own git calls may run (docs/ide-mcp-security.md §7).
#include <git/alignment.h>
#include <git/changes.h>
#include <git/client.h>
#include <git/history.h>
#include <git/repository.h>
#include <git/sshkeys.h>
#include <git/status.h>

#include <gtest/gtest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace std::string_literals;

namespace {

const std::string kId(40, 'a');

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A repository of its own, with a user, and autocrlf off unless a test turns it on.
class GitRepo : public ::testing::Test {
protected:
    void SetUp() override {
        git_ = git::findGit(build::currentEnvironment(), {});
        if (git_.empty()) {
            GTEST_SKIP() << "no git on PATH";
        }
        base_ = fs::canonical(fs::temp_directory_path()) /
                ("git_tests_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
        root_ = base_ / "repo";
        fs::create_directories(root_);
        run({"init", "-q", "-b", "main", "."});
        config("user.name", "Test Person");
        config("user.email", "test@example.com");
        config("core.autocrlf", "false");
        config("commit.gpgsign", "false");
    }
    void TearDown() override {
        client_.reset();
        std::error_code ec;
        for (fs::recursive_directory_iterator it(base_, ec), end; !ec && it != end; it.increment(ec)) {
            fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, ec);   // objects are read-only
        }
        fs::remove_all(base_, ec);
    }

    std::string run(const std::vector<std::string>& args) {
        build::ProcessOptions options;
        options.args = {git_.u8string()};
        options.args.insert(options.args.end(), args.begin(), args.end());
        options.cwd = root_;
        std::vector<std::string> lines;
        std::string error;
        const int code = build::runAndCapture(options, lines, error);
        std::string text;
        for (const std::string& line : lines) {
            text += line + "\n";
        }
        EXPECT_EQ(code, 0) << args[0] << ": " << text << error;
        return text;
    }
    void config(const std::string& key, const std::string& value) { run({"config", key, value}); }
    void write(const std::string& name, const std::string& text) {
        const fs::path file = root_ / fs::u8path(name);
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    void commit(const std::string& message) {
        run({"add", "-A"});
        run({"commit", "-q", "-m", message});
    }
    git::Client& client() {
        if (client_ == nullptr) {
            const git::Found found = git::findRepository(root_);
            EXPECT_TRUE(found.found) << found.problem;
            client_ = std::make_unique<git::Client>(git_, found.repository, base_ / "empty");
        }
        return *client_;
    }
    git::Status status() {
        git::Status status;
        const git::Output said = client().query(git::statusArguments());
        EXPECT_TRUE(said.ok()) << said.err;
        EXPECT_TRUE(git::parseStatus(said.out, status));
        return status;
    }
    // A program for a config to name: it writes its name beside the repository, and passes its input on.
    std::string trap(const std::string& name) {
        const fs::path script = base_ / (name + ".sh");
        std::ofstream(script, std::ios::binary) << "#!/bin/sh\necho ran > '" << (base_ / (name + ".ran")).generic_u8string() << "'\ncat\n";
        return "sh '" + script.generic_u8string() + "'";
    }
    std::string ran() const {
        std::string names;
        for (const fs::directory_entry& entry : fs::directory_iterator(base_)) {
            if (entry.path().extension() == ".ran") {
                names += entry.path().stem().string() + " ";
            }
        }
        return names;
    }

    fs::path git_;
    fs::path base_;
    fs::path root_;
    std::unique_ptr<git::Client> client_;
};

const git::StatusEntry* entryOf(const git::Status& status, const std::string& path) {
    for (const git::StatusEntry& entry : status.entries) {
        if (entry.path == path) {
            return &entry;
        }
    }
    return nullptr;
}

}  // namespace

TEST(GitStatus, ReadsEveryKindOfRecord) {
    const std::string ids = kId + " " + kId;
    const std::string text = "# branch.oid " + kId + "\0# branch.head feature/x\0# branch.upstream origin/feature/x\0# branch.ab +2 -13\0"s +
                             "1 .M N... 100644 100644 100644 " + ids + " src/a file.cpp\0"s + "1 A. N... 000000 100644 100644 " + ids +
                             " n\xC3\xA4me.txt\0"s + "2 R. N... 100644 100644 100644 " + ids + " R100 new name.h\0old name.h\0"s +
                             "u UU N... 100644 100644 100644 100644 " + ids + " " + kId + " both.txt\0"s + "? un tracked.txt\0! build/\0"s;
    git::Status status;
    ASSERT_TRUE(git::parseStatus(text, status));
    EXPECT_EQ(status.commit, kId);
    EXPECT_EQ(status.branch, "feature/x");
    EXPECT_EQ(status.upstream, "origin/feature/x");
    EXPECT_TRUE(status.counted);
    EXPECT_EQ(status.ahead, 2u);
    EXPECT_EQ(status.behind, 13u);
    ASSERT_EQ(status.entries.size(), 6u);
    EXPECT_EQ(status.entries[0].path, "src/a file.cpp");
    EXPECT_EQ(status.entries[0].state(), git::FileState::Modified);
    EXPECT_FALSE(status.entries[0].isStaged());
    EXPECT_EQ(status.entries[1].path, "n\xC3\xA4me.txt");
    EXPECT_EQ(status.entries[1].state(), git::FileState::Added);
    EXPECT_FALSE(status.entries[1].isUnstaged());
    EXPECT_EQ(status.entries[2].path, "new name.h");
    EXPECT_EQ(status.entries[2].oldPath, "old name.h");
    EXPECT_EQ(status.entries[2].state(), git::FileState::Renamed);
    EXPECT_EQ(status.entries[3].state(), git::FileState::Conflicted);
    EXPECT_FALSE(status.entries[3].isStaged());
    EXPECT_EQ(status.entries[4].path, "un tracked.txt");
    EXPECT_EQ(status.entries[4].state(), git::FileState::Untracked);
    EXPECT_EQ(status.entries[5].state(), git::FileState::Ignored);
}

TEST(GitStatus, KnowsNoBranchNoCommitAndNonsense) {
    git::Status status;
    ASSERT_TRUE(git::parseStatus("# branch.oid (initial)\0# branch.head (detached)\0"s, status));
    EXPECT_EQ(status.commit, "");
    EXPECT_EQ(status.branch, "");
    EXPECT_FALSE(status.counted);
    EXPECT_TRUE(git::parseStatus("", status));
    EXPECT_FALSE(git::parseStatus("fatal: not a git repository", status));
    EXPECT_FALSE(git::parseStatus("1 .M N...\0"s, status));
}

TEST(GitStatus, DatesAreRelative) {
    EXPECT_EQ(git::relativeDate(1000, 1030), "just now");
    EXPECT_EQ(git::relativeDate(1000, 1060), "1 minute ago");
    EXPECT_EQ(git::relativeDate(0, 5 * 3600), "5 hours ago");
    EXPECT_EQ(git::relativeDate(0, 30 * 3600), "yesterday");
    EXPECT_EQ(git::relativeDate(0, 5 * 86400), "5 days ago");
    EXPECT_EQ(git::relativeDate(0, 400 * 86400), "13 months ago");
    EXPECT_EQ(git::relativeDate(0, 800 * 86400), "2 years ago");
}

TEST(GitChanges, NamesAddedChangedAndDeletedLines) {
    const std::vector<git::LineChange> changes = git::changesOf(L"a\nb\nc\nd\ne\n", L"a\r\nB\r\nc\r\ne\r\nf\r\n");
    ASSERT_EQ(changes.size(), 3u);
    EXPECT_EQ(changes[0], (git::LineChange{1, 1, 1, 1}));
    EXPECT_EQ(changes[1], (git::LineChange{3, 1, 3, 0}));
    EXPECT_EQ(changes[2], (git::LineChange{5, 0, 4, 1}));
    std::size_t old = 0;
    EXPECT_TRUE(git::oldLineOf(changes, 0, old));
    EXPECT_EQ(old, 0u);
    EXPECT_FALSE(git::oldLineOf(changes, 1, old));
    EXPECT_TRUE(git::oldLineOf(changes, 2, old));
    EXPECT_EQ(old, 2u);
    EXPECT_TRUE(git::oldLineOf(changes, 3, old));   // past the deleted one
    EXPECT_EQ(old, 4u);
    EXPECT_FALSE(git::oldLineOf(changes, 4, old));
}

TEST(GitChanges, MarksTheWordsThatDiffer) {
    const git::WordChanges words = git::wordChanges(L"int total = sum(a, b);", L"int count = sum(a, b, c);");
    ASSERT_EQ(words.before.size(), 1u);
    EXPECT_EQ(words.before[0], (std::pair<std::size_t, std::size_t>(4, 5)));
    ASSERT_EQ(words.after.size(), 2u);
    EXPECT_EQ(words.after[0], (std::pair<std::size_t, std::size_t>(4, 5)));
    EXPECT_EQ(words.after[1], (std::pair<std::size_t, std::size_t>(20, 3)));
    EXPECT_TRUE(git::wordChanges(L"return total;", L"while (next()) {").before.empty());
}

TEST(GitChanges, OfALongNameOnlyWhatDiffersIsMarked) {
    const git::WordChanges words = git::wordChanges(L"use(characterOffsetInLine);", L"use(characterCountInLine);");
    ASSERT_EQ(words.before.size(), 1u);
    EXPECT_EQ(words.before[0], (std::pair<std::size_t, std::size_t>(13, 6)));
    ASSERT_EQ(words.after.size(), 1u);
    EXPECT_EQ(words.after[0], (std::pair<std::size_t, std::size_t>(13, 5)));
    // Indentation only when asked for, and a short name as a whole.
    EXPECT_EQ(git::wordChanges(L"  f(total);", L"f(totals);").before, (std::vector<std::pair<std::size_t, std::size_t>>{{4, 5}}));
    EXPECT_EQ(git::wordChanges(L"  f();", L"f();", true).before, (std::vector<std::pair<std::size_t, std::size_t>>{{0, 2}}));
}

namespace {

// "=" the same, "~" re-indented, "*" became the other, "-" and "+".
std::string shape(const git::Alignment& alignment) {
    std::string all;
    for (const git::AlignedLine& line : alignment.lines) {
        all += "=~*-+"[static_cast<std::size_t>(line.kind)];
    }
    return all;
}

std::string shape(const std::wstring& before, const std::wstring& after) {
    return shape(git::align(before, after));
}

}  // namespace

TEST(GitAlignment, LinesArePairedByWhatTheySay) {
    EXPECT_EQ(shape(L"a\nb\n", L"a\nb\n"), "==");
    EXPECT_EQ(shape(L"", L"a\n"), "+");
    // By position the call would be paired with the comment.
    EXPECT_EQ(shape(L"start();\nint total = sum(a, b);\nend();\n", L"start();\n// Says why.\nint total = sum(a, b, c);\nend();\n"), "=+*=");
    EXPECT_EQ(shape(L"start();\nint total = sum(a);\nend();\n", L"start();\nwhile (next()) {\nend();\n"), "=-+=");
    // The names decide, not how many brackets are alike.
    EXPECT_EQ(shape(L"info.message = nameOf(context_.message);\n",
                    L"info.message = context_.message != nullptr ? nameOf(context_.message) : \"\";\n"
                    L"info.enabled = context_.message == nullptr || on(context_.message);\n"), "*+");
}

TEST(GitAlignment, AWrapperTakenAwayLeavesItsLinesReindented) {
    const std::wstring before = L"class A {\n    void f() {\n        one();\n    }\n\n    void g() {\n        two();\n    }\n}\n";
    const std::wstring after = L"void f() {\n    one();\n}\n\nvoid g() {\n    two();\n}\n";
    const git::Alignment alignment = git::align(before, after);
    EXPECT_EQ(shape(alignment), "-~~~=~~-=") << "the last brace is where one was";
    EXPECT_EQ(alignment.changes.size(), 1u);
    EXPECT_EQ(shape(L"f(a);  \n", L"f(a);\n"), "*") << "spaces after the text aren't indentation";
}

// Whatever the texts: every line once and in order, and the changes make one text the other.
TEST(GitAlignment, ItsChangesTakeOneTextIntoTheOther) {
    std::uint32_t seed = 7;
    const auto next = [&seed](std::uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % below;
    };
    const char* kLines[] = {"", "}", "{", "one();", "two(a, b);", "two(a, c);", "// words of a comment", "return total;", "return count;", "  "};
    for (int round = 0; round < 400; ++round) {
        std::vector<std::string> lines;
        for (std::uint32_t i = next(40); i > 0; --i) {
            lines.push_back(std::string(4 * next(3), ' ') + kLines[next(10)]);
        }
        std::string before;
        std::string after;
        for (const std::string& line : lines) {
            before += line + "\n";
            switch (next(6)) {
                case 0: break;
                case 1: after += "    " + line + "\n"; break;
                case 2: after += std::string(kLines[next(10)]) + "\n" + line + "\n"; break;
                default: after += line + "\n"; break;
            }
        }
        std::wstring a;
        std::wstring b;
        ASSERT_TRUE(git::textOf(before, a) && git::textOf(after, b));
        const git::Alignment alignment = git::align(a, b);
        std::size_t i = 0;
        std::size_t j = 0;
        for (const git::AlignedLine& line : alignment.lines) {
            ASSERT_EQ(line.oldLine, i);
            ASSERT_EQ(line.newLine, j);
            i += line.kind == git::AlignedLine::Kind::Added ? 0 : 1;
            j += line.kind == git::AlignedLine::Kind::Removed ? 0 : 1;
        }
        std::string now = before;
        for (auto change = alignment.changes.rbegin(); change != alignment.changes.rend(); ++change) {
            now = git::withChange(now, after, *change);
        }
        ASSERT_EQ(now, after) << before;
    }
}

TEST(GitAlignment, LargeTextsDoNotTakeLong) {
    std::wstring before;
    std::wstring after;
    for (int i = 0; i < 5000; ++i) {
        const std::wstring number = std::to_wstring(i);
        before += L"    call(first" + number + L", second);\n";
        after += i % 5 == 0 ? L"call(third" + number + L", second);\n" : L"call(first" + number + L", second);\n";
    }
    const auto from = std::chrono::steady_clock::now();
    const std::string found = shape(before, after);
    EXPECT_EQ(std::count(found.begin(), found.end(), '~'), 4000);
    EXPECT_EQ(std::count(found.begin(), found.end(), '*'), 1000);
    EXPECT_LT(std::chrono::steady_clock::now() - from, std::chrono::seconds(5));
}

TEST(GitChanges, LineEndsFollowTheOtherText) {
    EXPECT_EQ(git::withLineEndsOf("a\r\nb\r\nc", "x\ny\n"), "a\nb\nc");
    EXPECT_EQ(git::withLineEndsOf("a\nb\n", "x\r\ny\r\n"), "a\r\nb\r\n");
    EXPECT_EQ(git::withLineEndsOf("a\r\n", ""), "a\n");
    std::wstring text;
    EXPECT_TRUE(git::textOf("\xEF\xBB\xBFn\xC3\xA4h", text));
    EXPECT_EQ(text, L"n\u00E4h");
    EXPECT_FALSE(git::textOf("a\0b"s, text));
    EXPECT_FALSE(git::textOf("\xFF\xFE", text));
}

// Every change of every pair, each applied alone: git takes it, and all of them together make the new text.
TEST_F(GitRepo, PatchesApply) {
    const std::vector<std::pair<std::string, std::string>> pairs = {
        {"1\n2\n3\n4\n5\n6\n7\n8\n9\n", "1\ntwo\n3\n4\n5\n6\n7\n8\n8b\n9\n"},
        {"1\n2\n3\n", "0\n1\n2\n3\n4\n"},
        {"1\n2\n3", "1\n2\n3\n4\n"},
        {"1\n2\n3\n4\n", "1\n2\n3"},
        {"1\n2\n", ""},
        {"1\r\n2\r\n3\r\n", "1\r\nzwei\r\n3\r\n"},
        {"1\n2\n3\n", "1\r\nzwei\r\n3\r\n"},   // a work tree with CRLF, a repository with LF
        {"a {\n  one\n\n  two\n}\n", "one\n\ntwo\n"},
        {"one\n\ntwo", "a {\n  one\n\n  two\n}\n"},
    };
    for (const std::string name : {"plain.txt", "with space.txt", "n\xC3\xA4me.txt", "aligned.txt"}) {
        const bool aligned = name == "aligned.txt";
        for (const auto& [before, after] : pairs) {
            write(name, before);
            run({"add", "--", name});
            std::string now = before;
            std::wstring a;
            std::wstring b;
            for (int step = 0; step < 10; ++step) {
                ASSERT_TRUE(git::textOf(now, a) && git::textOf(after, b));
                const std::vector<git::LineChange> changes = aligned ? git::align(a, b).changes : git::changesOf(a, b);
                if (changes.empty()) {
                    break;
                }
                git::ActOptions patch;
                patch.input = git::patchFor(name, now, after, changes.back());
                const git::Output check = client().act({"apply", "--cached", "--check", "-"}, patch);
                ASSERT_TRUE(check.ok()) << check.err << patch.input;
                ASSERT_TRUE(client().act({"apply", "--cached", "-"}, patch).ok());
                now = client().blob(":" + name, true).out;
            }
            EXPECT_EQ(now, git::withLineEndsOf(after, before)) << name;
        }
    }
}

TEST_F(GitRepo, StatusOfARealRepository) {
    write("a.txt", "a\n");
    write("old name.txt", "one\ntwo\nthree\n");
    write(".gitignore", "build/\n");
    commit("first");
    write("a.txt", "b\n");
    run({"mv", "old name.txt", "sub name.txt"});
    write("n\xC3\xA4me.txt", "x\n");
    write("build/out.obj", "x\n");
    write("dir/deep/new.txt", "x\n");
    const git::Status now = status();
    EXPECT_EQ(now.branch, "main");
    ASSERT_NE(entryOf(now, "a.txt"), nullptr);
    EXPECT_EQ(entryOf(now, "a.txt")->state(), git::FileState::Modified);
    ASSERT_NE(entryOf(now, "sub name.txt"), nullptr);
    EXPECT_EQ(entryOf(now, "sub name.txt")->oldPath, "old name.txt");
    ASSERT_NE(entryOf(now, "n\xC3\xA4me.txt"), nullptr);
    ASSERT_NE(entryOf(now, "dir/deep/new.txt"), nullptr);
    ASSERT_NE(entryOf(now, "build/"), nullptr);
    EXPECT_TRUE(entryOf(now, "build/")->ignored);
}

TEST_F(GitRepo, BlameAndLog) {
    write("a.txt", "one\ntwo\n");
    commit("first one");
    write("a.txt", "one\nzwei\n");
    commit("second one");
    const std::vector<git::BlameLine> lines =
        git::parseBlame(client().query({"blame", "--porcelain", "--no-textconv", "HEAD", "--", "a.txt"}).out);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0].summary, "first one");
    EXPECT_EQ(lines[1].summary, "second one");
    EXPECT_EQ(lines[1].author, "Test Person");
    EXPECT_EQ(lines[1].line, 2u);
    EXPECT_GT(lines[1].time, 0);
    const std::vector<git::LogEntry> log = git::parseLog(client().query(git::logArguments(10)).out);
    ASSERT_EQ(log.size(), 2u);
    EXPECT_EQ(log[0].subject, "second one");
    EXPECT_EQ(log[1].author, "Test Person");
}

TEST_F(GitRepo, NothingTheConfigNamesRuns) {
    write("a.txt", "one\ntwo\n");
    write(".gitattributes", "*.txt filter=evil diff=evil\n");
    commit("first");
    fs::create_directories(root_ / "hooks");
    for (const char* hook : {"post-index-change", "pre-commit"}) {
        std::ofstream(root_ / "hooks" / hook, std::ios::binary) << "#!/bin/sh\n" << trap("hook") << " < /dev/null\n";
    }
    config("core.hooksPath", (root_ / "hooks").generic_u8string());
    config("core.fsmonitor", trap("fsmonitor"));
    config("diff.external", trap("external"));
    config("diff.evil.command", trap("command"));
    config("diff.evil.textconv", trap("textconv"));
    config("filter.evil.clean", trap("clean"));
    config("filter.evil.smudge", trap("smudge"));
    config("filter.evil.required", "true");
    config("core.pager", trap("pager"));
    config("gpg.program", trap("gpg"));
    config("log.showSignature", "true");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    write("a.txt", "one\nTWO\n");   // the same size: only its content says it changed
    EXPECT_EQ(client().config().filters, std::vector<std::string>{"evil"});
    EXPECT_TRUE(client().filtersOff());
    ASSERT_NE(entryOf(status(), "a.txt"), nullptr);
    EXPECT_NE(client().query({"diff", "--no-ext-diff", "--no-textconv"}).out.find("+TWO"), std::string::npos);
    EXPECT_EQ(client().blob("HEAD:a.txt").out, "one\ntwo\n");
    EXPECT_TRUE(client().query({"blame", "--porcelain", "--no-textconv", "HEAD", "--", "a.txt"}).ok());
    EXPECT_TRUE(client().query(git::logArguments(5)).ok());
    EXPECT_EQ(ran(), "");

    client().setTrusted(true);   // now its filters do, and still nothing else
    EXPECT_EQ(client().blob("HEAD:a.txt").out, "one\ntwo\n");
    EXPECT_EQ(ran(), "smudge ");
}

// A repository in this one has a config of its own, which `-c filter.<name>` for this one's names says nothing about.
TEST_F(GitRepo, NothingASubmodulesConfigNamesRuns) {
    const fs::path outer = root_;
    root_ = outer / "sub";
    fs::create_directories(root_);
    run({"init", "-q", "-b", "main", "."});
    config("user.name", "Test Person");
    config("user.email", "test@example.com");
    write("in.txt", "one\n");
    commit("Inner");
    root_ = outer;
    commit("Outer");
    root_ = outer / "sub";
    write(".gitattributes", "*.txt filter=inner\n");
    config("filter.inner.clean", trap("clean"));
    config("core.fsmonitor", trap("fsmonitor"));
    write("in.txt", "two\n");
    root_ = outer;
    config("diff.submodule", "diff");

    status();
    std::vector<std::string> args = git::diffArguments();
    EXPECT_TRUE(client().query(args).ok());
    args.push_back("--cached");
    EXPECT_TRUE(client().query(args).ok());
    EXPECT_EQ(ran(), "");
    run({"diff"});
    EXPECT_NE(ran(), "") << "the trap doesn't work";
}

TEST_F(GitRepo, TheUsersOwnCallsUseTheirConfig) {
    write("a.txt", "one\n");
    commit("first");
    fs::create_directories(root_ / "hooks");
    std::ofstream(root_ / "hooks" / "pre-commit", std::ios::binary) << "#!/bin/sh\n" << trap("hook") << " < /dev/null\n";
    config("core.hooksPath", (root_ / "hooks").generic_u8string());
    write("a.txt", "two\n");
    git::ActOptions message;
    message.input = "from stdin\n";
    const git::Output done = client().act({"commit", "-a", "-F", "-"}, message);
    ASSERT_TRUE(done.ok()) << done.err;
    EXPECT_EQ(ran(), "hook ");
    EXPECT_EQ(git::parseLog(client().query(git::logArguments(1)).out).at(0).subject, "from stdin");
}

TEST_F(GitRepo, AutocrlfIsAppliedToWhatIsRead) {
    config("core.autocrlf", "true");
    write("a.txt", "one\r\ntwo\r\n");
    commit("first");
    EXPECT_EQ(client().blob("HEAD:a.txt", true).out, "one\ntwo\n");
    EXPECT_EQ(client().blob("HEAD:a.txt").out, "one\r\ntwo\r\n");
}

TEST_F(GitRepo, AConfigThatLeadsAwayStopsEveryCall) {
    write("a.txt", "one\n");
    commit("first");
    ASSERT_TRUE(client().query(git::statusArguments()).ok());
    const std::string plain = read(root_ / ".git" / "config");
    const auto refused = [&](const std::string& more) {
        write(".git/config", plain + more);
        const git::Output said = client().query(git::statusArguments());
        const git::Output act = client().act({"status"});
        EXPECT_FALSE(said.started) << more;
        EXPECT_FALSE(act.started) << more;
        return said.err;
    };
    EXPECT_NE(refused("[include]\n\tpath = //server.invalid/share/config\n").find("include.path"), std::string::npos);
    EXPECT_NE(refused("[core]\n\tworktree = //server.invalid/share\n").find("off this computer"), std::string::npos);
    EXPECT_NE(refused("[core]\n\tattributesFile = \\\\\\\\server.invalid\\\\share\\\\a\n").find("off this computer"), std::string::npos);
    EXPECT_NE(refused("[some]\n\tthing = //server.invalid/share\n").find("some.thing"), std::string::npos);
    write("../more", "[includeIf \"gitdir:**\"]\n\tpath = //server.invalid/x\n");
    EXPECT_NE(refused("[include]\n\tpath = ../../more\n").find("off this computer"), std::string::npos);
    EXPECT_NE(refused("[core]\n\tworktree = " + base_.generic_u8string() + "\n").find("another folder"), std::string::npos);
    write(".git/config", plain + "[remote \"origin\"]\n\turl = //server.invalid/share/repo\n");   // only the user goes there
    EXPECT_TRUE(client().query(git::statusArguments()).ok());
    write(".git/objects/info/alternates", "//server.invalid/share/objects\n");
    EXPECT_NE(client().query(git::statusArguments()).err.find("borrows objects"), std::string::npos);
}

TEST_F(GitRepo, FollowsAGitFileButNotOffThisComputer) {
    write("a.txt", "one\n");
    commit("first");
    run({"worktree", "add", "-q", "-b", "side", (base_ / "tree").generic_u8string()});
    const git::Found tree = git::findRepository(base_ / "tree");
    ASSERT_TRUE(tree.found) << tree.problem;
    EXPECT_TRUE(fs::equivalent(tree.repository.commonDir, root_ / ".git"));
    git::Client other(git_, tree.repository, base_ / "empty");
    git::Status now;
    ASSERT_TRUE(git::parseStatus(other.query(git::statusArguments()).out, now));
    EXPECT_EQ(now.branch, "side");

    fs::create_directories(root_ / "in" / "side");
    EXPECT_EQ(git::findRepository(root_ / "in" / "side").repository.root, root_);
    fs::create_directories(base_ / "away");
    std::ofstream(base_ / "away" / ".git") << "gitdir: //server.invalid/share/repo.git\n";
    const git::Found away = git::findRepository(base_ / "away");
    EXPECT_FALSE(away.found);
    EXPECT_NE(away.problem.find("off this computer"), std::string::npos);
    EXPECT_FALSE(git::findRepository(fs::path(L"\\\\server.invalid\\share")).problem.empty());
    const git::Found none = git::findRepository(base_);
    EXPECT_FALSE(none.found);
}

TEST_F(GitRepo, GitIsNotTakenFromTheFolder) {
    std::ofstream(root_ / "git.exe") << "not git";
    const std::string there = git_.parent_path().u8string();
    EXPECT_EQ(git::findGit({{"PATH", root_.u8string() + ";.;" + there}}, root_), git_);
    EXPECT_TRUE(git::findGit({{"PATH", root_.u8string() + ";."}}, root_).empty());
}

TEST(GitChanges, TakingAChangeBackGivesTheOldLines) {
    const std::vector<std::pair<std::wstring, std::wstring>> cases = {
        {L"a\nb\nc\n", L"a\nB\nc\n"}, {L"a\nb\nc\n", L"a\nc\n"},     {L"a\nc\n", L"a\nb\nc\n"},      {L"a\nb", L"a"},
        {L"a", L"a\nb"},              {L"a\nb\n", L""},              {L"", L"a\n"},                  {L"a\nb\nc", L"a\nb\nX"},
        {L"a\nb\n", L"X\na\nb\n"},    {L"a\nb\nc\n", L"b\nc\n"},     {L"a\nb\nc\nd\n", L"A\nb\nc\nD\n"},
    };
    for (const auto& [before, after] : cases) {
        for (const bool windows : {false, true}) {
            std::wstring now = after;
            for (std::size_t i = 0; windows && (i = now.find(L'\n', i)) != std::wstring::npos; i += 2) {
                now.insert(i, 1, L'\r');
            }
            // One after the other, the last first: nothing is left.
            const std::vector<git::LineChange> changes = git::changesOf(before, now);
            ASSERT_FALSE(changes.empty());
            for (auto change = changes.rbegin(); change != changes.rend(); ++change) {
                const git::Replacement back = git::takeBack(before, now, *change);
                ASSERT_LE(back.offset + back.length, now.size());
                now.replace(back.offset, back.length, back.text);
            }
            EXPECT_TRUE(git::changesOf(before, now).empty());
            if (!windows) {
                EXPECT_EQ(now, before);
            } else if (std::count(after.begin(), after.end(), L'\n') > 1) {
                EXPECT_EQ(std::count(now.begin(), now.end(), L'\n'), std::count(now.begin(), now.end(), L'\r'));
            }
        }
    }
}

TEST(GitChanges, OneChangeOverKeepsTheOthersAndTheLineEnds) {
    const std::string before = "a\nb\nc\nd\n";
    const std::string after = "A\r\nb\r\nc\r\nD\r\n";
    const std::vector<git::LineChange> changes = git::changesOf(L"a\nb\nc\nd\n", L"A\r\nb\r\nc\r\nD\r\n");
    ASSERT_EQ(changes.size(), 2u);
    EXPECT_EQ(git::withChange(before, after, changes[0]), "A\nb\nc\nd\n");
    EXPECT_EQ(git::withChange(before, after, changes[1]), "a\nb\nc\nD\n");
    EXPECT_EQ(git::withChange("a\nb", "a\nb\nc", {2, 0, 2, 1}), "a\nb\nc");
}

TEST(GitRepository, AddressesTurnIntoEachOtherAndLoseTheirPassword) {
    EXPECT_EQ(git::withoutPassword("https://me:secret@github.com/a/b.git"), "https://github.com/a/b.git");
    EXPECT_EQ(git::withoutPassword("https://token@github.com/a/b.git"), "https://github.com/a/b.git");
    EXPECT_EQ(git::withoutPassword("ssh://git:x@host/a"), "ssh://git@host/a");
    EXPECT_EQ(git::withoutPassword("https://github.com/a@b"), "https://github.com/a@b");
    EXPECT_EQ(git::withoutPassword("git@github.com:a/b.git"), "git@github.com:a/b.git");
    EXPECT_EQ(git::hostOf("git@github.com:a/b.git"), "github.com");
    EXPECT_EQ(git::hostOf("https://me@host.example:8443/a"), "host.example");
    EXPECT_EQ(git::hostOf("C:\\repos\\a"), "");
    EXPECT_EQ(git::hostOf("C:/repos/a"), "");
    EXPECT_EQ(git::hostOf("../a:b"), "");
    EXPECT_EQ(git::hostOf("ssh://-oProxyCommand=x/a"), "");
    EXPECT_TRUE(git::isSsh("git@github.com:a/b.git"));
    EXPECT_FALSE(git::isSsh("https://github.com/a/b.git"));
    EXPECT_EQ(git::sshAddress("https://github.com/a/b.git"), "git@github.com:a/b.git");
    EXPECT_EQ(git::sshAddress("git@github.com:a/b.git"), "") << "it is one";
    EXPECT_EQ(git::sshAddress("https://host:8443/a"), "") << "ssh's port isn't known";
    EXPECT_EQ(git::webAddress("git@github.com:a/b.git"), "https://github.com/a/b");
    EXPECT_EQ(git::webAddress("https://github.com/a/b&calc"), "");
    EXPECT_EQ(git::webAddress("C:/repos/a"), "");
    EXPECT_FALSE(git::isPlainName("--force"));
    EXPECT_FALSE(git::isPlainName(""));
    EXPECT_TRUE(git::isPlainName("feature/x"));
}

TEST_F(GitRepo, ARepositorysBranchesStashesTagsAndWorktrees) {
    write("a.txt", "one\n");
    write("old.txt", "a\nb\nc\nd\n");
    run({"add", "-A"});
    run({"commit", "-q", "-m", "First"});
    run({"init", "-q", "--bare", "../far"});
    run({"remote", "add", "origin", "../far"});
    run({"push", "-q", "-u", "origin", "main"});
    run({"remote", "add", "web", "https://me:secret@example.com/a/b.git"});
    run({"tag", "v1"});
    run({"switch", "-q", "-c", "side"});
    write("a.txt", "two\n");
    write("new.txt", "n\n");
    run({"mv", "old.txt", "renamed.txt"});
    run({"add", "-A"});
    run({"commit", "-q", "-m", "Side"});
    run({"switch", "-q", "main"});
    write("b.txt", "main moved on\n");
    run({"add", "-A"});
    run({"commit", "-q", "-m", "Ahead"});
    write("a.txt", "stashed\n");
    write("loose.txt", "untracked\n");
    run({"stash", "push", "-q", "--include-untracked", "-m", "trying"});
    run({"worktree", "add", "-q", "../beside", "side"});

    git::RepositoryInfo info = git::readRepository(client());
    ASSERT_EQ(info.branches.size(), 3u);
    ASSERT_NE(info.currentBranch(), nullptr);
    EXPECT_EQ(info.currentBranch()->name, "main");
    EXPECT_EQ(info.currentBranch()->upstream, "origin/main");
    EXPECT_EQ(info.currentBranch()->ahead, 1u);
    EXPECT_EQ(info.currentBranch()->behind, 0u);
    EXPECT_TRUE(info.branches[2].remote);
    ASSERT_EQ(info.remotes.size(), 2u);
    EXPECT_EQ(info.remotes[1].url, "https://example.com/a/b.git");
    ASSERT_EQ(info.stashes.size(), 1u);
    EXPECT_EQ(info.stashes[0].message, "On main: trying");
    ASSERT_EQ(info.tags.size(), 1u);
    EXPECT_EQ(info.tags[0].name, "v1");
    ASSERT_EQ(info.worktrees.size(), 2u);
    EXPECT_TRUE(info.worktrees[0].main);
    EXPECT_EQ(info.worktrees[1].branch, "side");
    EXPECT_EQ(info.userName, "Test Person");
    EXPECT_TRUE(info.ownName && info.ownEmail);
    EXPECT_FALSE(info.merging);

    const auto names = [](const git::Comparison& comparison) {
        std::string out;
        for (const git::ComparedFile& file : comparison.files) {
            out += file.path + (file.oldPath.empty() ? "" : "<" + file.oldPath) + " " + git::stateName(file.state) + ", ";
        }
        return comparison.ok ? out : "failed";
    };
    EXPECT_EQ(names(git::compareBranches(client(), "main", "side")), "a.txt modified, new.txt added, renamed.txt<old.txt renamed, ") << "not main's b.txt";
    EXPECT_EQ(names(git::compareStash(client(), info.stashes[0].commit)), "a.txt modified, loose.txt untracked, ");
    EXPECT_EQ(names(git::compareBranches(client(), "main", "nowhere")), "failed");
    EXPECT_EQ(names(git::compareBranches(client(), "--output=x", "side")), "failed");

    run({"switch", "-q", "-c", "clash"});
    write("a.txt", "clash\n");
    run({"commit", "-q", "-a", "-m", "Clash"});
    EXPECT_FALSE(client().act({"merge", "side"}).ok());
    EXPECT_TRUE(git::readRepository(client()).merging);
}

TEST_F(GitRepo, ReadsMuchOutputWithoutWaiting) {
    // 8 MB, which was half a minute through a pipe of 4 KB looked at every 15 ms.
    const std::string big(std::size_t{8} << 20, 'x');
    write("big.txt", big);
    run({"add", "-A"});
    run({"commit", "-q", "-m", "Big"});
    client();
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(client().query({"cat-file", "blob", "HEAD:big.txt"}).out.size(), big.size());
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(10));
}

TEST_F(GitRepo, AFilesHistoryGoesThroughItsRenames) {
    const auto lines = [](int from) {
        std::string text;
        for (int i = from; i < from + 20; ++i) {
            text += "line " + std::to_string(i) + "\n";
        }
        return text;
    };
    write("old [x].txt", lines(0));
    write("other.txt", "a\n");
    commit("Added");
    write("other.txt", "b\n");
    commit("Not it");
    run({"mv", "old [x].txt", "new.txt"});
    commit("Renamed");
    write("new.txt", lines(1));
    commit("Changed");
    const git::History history = git::readFileHistory(client(), "new.txt");
    ASSERT_EQ(history.commits.size(), 3u);
    ASSERT_EQ(history.changes.size(), 3u);
    EXPECT_EQ(history.commits[0].subject, "Changed");
    EXPECT_EQ(history.head, history.commits[0].id);
    EXPECT_EQ(history.changes[0].path, "new.txt");
    EXPECT_EQ(history.changes[0].from, history.commits[1].id);
    EXPECT_EQ(history.changes[1].state, git::FileState::Renamed);
    EXPECT_EQ(history.changes[1].oldPath, "old [x].txt");
    EXPECT_EQ(history.changes[2].state, git::FileState::Added);
    EXPECT_EQ(history.changes[2].path, "old [x].txt");
    EXPECT_EQ(history.changes[2].from, "");
    const git::History cut = git::readFileHistory(client(), "new.txt", 2);
    EXPECT_TRUE(cut.more);
    EXPECT_EQ(cut.changes.size(), 2u);
    EXPECT_TRUE(git::readFileHistory(client(), "none.txt").commits.empty());
    EXPECT_TRUE(git::readFileHistory(client(), "*.txt").commits.empty()) << "a name, not a pattern";
}

TEST(FileHistory, AMergeWithoutAChangeListedIsStillOfTheFile) {
    const auto record = [](const std::string& id, const std::string& parents) { return "\x02" + id + "\x01" + parents + "\x01" "5\x01" "A\x01" "a@example.invalid\x01S" + std::string(1, '\0'); };
    const std::string z(1, '\0');
    const git::History history = git::parseFileHistory(record("m", "b c") + record("b", "a") + "\nR090" + z + "x.txt" + z + "y.txt" + z + record("a", "") + "\nA" + z + "x.txt" + z, "y.txt");
    ASSERT_EQ(history.changes.size(), 3u);
    EXPECT_EQ(history.changes[0].path, "y.txt");
    EXPECT_EQ(history.changes[0].from, "b");
    EXPECT_EQ(history.changes[1].oldPath, "x.txt");
    EXPECT_EQ(history.changes[2].path, "x.txt");
}

TEST_F(GitRepo, HowBranchesStandAgainstTheMainOne) {
    write("a.txt", "one\n");
    commit("First");
    run({"switch", "-q", "-c", "merged"});
    write("b.txt", "b\n");
    commit("Side");
    run({"switch", "-q", "main"});
    run({"branch", "passed"});
    write("a.txt", "two\n");
    commit("Second");
    run({"merge", "-q", "--no-edit", "merged"});
    run({"switch", "-q", "-c", "open"});
    write("c.txt", "c\n");
    commit("Third");
    run({"tag", "-a", "v1", "-m", "a tag"});
    write("c.txt", "d\n");
    commit("Fourth");

    const git::RepositoryInfo info = git::readRepository(client());
    EXPECT_EQ(info.main, "main");
    const auto branch = [&info](const std::string& name) {
        return *std::find_if(info.branches.begin(), info.branches.end(), [&name](const git::Branch& one) { return one.name == name; });
    };
    EXPECT_EQ(branch("open").notInMain, 2u);
    EXPECT_FALSE(branch("open").inMain);
    EXPECT_TRUE(branch("merged").inMain);
    EXPECT_GT(branch("merged").inMainSince, 0);
    EXPECT_TRUE(branch("passed").inMain);
    EXPECT_EQ(branch("passed").inMainSince, 0) << "it has no line of its own";
    const git::RepositoryInfo again = git::readRepository(client(), &info);
    EXPECT_EQ(again.main, "main");
    EXPECT_EQ(again.branches[0].notInMain, info.branches[0].notInMain);

    const git::History history = git::readHistory(client());
    ASSERT_EQ(history.commits.size(), 6u);
    EXPECT_FALSE(history.more);
    EXPECT_EQ(history.commits[0].subject, "Fourth");
    EXPECT_EQ(history.head, history.commits[0].id);
    EXPECT_EQ(history.commits[0].author, "Test Person");
    EXPECT_EQ(history.commits[0].email, history.userEmail);
    const auto tag = std::find_if(history.refs.begin(), history.refs.end(), [](const git::Ref& ref) { return ref.kind == git::Ref::Kind::Tag; });
    ASSERT_NE(tag, history.refs.end());
    EXPECT_EQ(tag->commit, history.commits[1].id) << "the commit, not the tag's own object";
    const git::Comparison last = git::filesOf(client(), history.commits.front());
    ASSERT_EQ(last.files.size(), 1u);
    EXPECT_EQ(last.files[0].path, "c.txt");
    EXPECT_EQ(last.files[0].from, history.commits[1].id);
    const git::Comparison root = git::filesOf(client(), history.commits.back());
    ASSERT_EQ(root.files.size(), 1u);
    EXPECT_EQ(root.files[0].state, git::FileState::Added);
    const std::string stamp = git::historyStamp(client());
    EXPECT_EQ(git::historyStamp(client()), stamp);
    run({"branch", "another"});
    EXPECT_NE(git::historyStamp(client()), stamp);
    const git::History cut = git::readHistory(client(), 2);
    EXPECT_TRUE(cut.more && cut.commits.size() == 2);
}

TEST_F(GitRepo, AnEmptyRepositoryHasNothingToList) {
    const git::RepositoryInfo info = git::readRepository(client());
    EXPECT_TRUE(info.branches.empty() && info.remotes.empty() && info.stashes.empty() && info.tags.empty());
    EXPECT_EQ(info.worktrees.size(), 1u);
    EXPECT_TRUE(info.main.empty());
    EXPECT_TRUE(git::readHistory(client()).commits.empty());
}

TEST(SshKeys, WhatSshSays) {
    EXPECT_EQ(git::fingerprintAsked("The authenticity of host 'github.com (1.2.3.4)' can't be established.\nED25519 key fingerprint is "
                                    "SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU.\nAre you sure (yes/no/[fingerprint])? "),
              "SHA256:+DiY3wvvV6TuJJhbpZisF/zLDA0zPMSvHdkr4UvCOqU");
    EXPECT_EQ(git::fingerprintAsked("Enter passphrase for key 'SHA256:abc':"), "");

    git::Output output;
    output.started = true;
    output.exitCode = 1;
    output.err = "Hi someone! You've successfully authenticated, but GitHub does not provide shell access.\n";
    EXPECT_TRUE(git::resultOfTry(output).accepted);
    EXPECT_EQ(git::resultOfTry(output).user, "someone");
    output.exitCode = 255;
    output.err = "git@github.com: Permission denied (publickey).\n";
    EXPECT_FALSE(git::resultOfTry(output).accepted);
    EXPECT_NE(git::resultOfTry(output).message.find("doesn't know this key"), std::string::npos);
    EXPECT_FALSE(git::resultOfTry(git::Output()).accepted) << "ssh never started";
}

TEST(SshKeys, SitesWithAnotherSshHost) {
    EXPECT_EQ(git::sshAddress("https://bitbucket.org/team/app.git"), "git@ssh.bitbucket.org:team/app.git");
    EXPECT_EQ(git::webAddress("git@ssh.bitbucket.org:team/app.git"), "https://bitbucket.org/team/app");
    EXPECT_EQ(git::sshAddress("https://someone@dev.azure.com/org/project/_git/app"), "git@ssh.dev.azure.com:v3/org/project/app");
    EXPECT_EQ(git::sshAddress("https://dev.azure.com/org/project"), "");
    EXPECT_EQ(git::webAddress("git@ssh.dev.azure.com:v3/org/project/app"), "https://dev.azure.com/org/project/_git/app");
}

TEST(SshKeys, APassphraseNeedsSomethingToAskForIt) {
    git::NewKey key;
    key.file = fs::temp_directory_path() / "codetools_no_such_key";
    key.passphrase = true;
    EXPECT_FALSE(git::makeKey({"C:/none/ssh.exe", "C:/none/ssh-keygen.exe"}, key, {}).started);
}

TEST(SshKeys, OnlyAPublicKeyIsOne) {
    EXPECT_EQ(git::publicKeyLine("ssh-ed25519 AAAA me\r\n"), "ssh-ed25519 AAAA me");
    EXPECT_EQ(git::publicKeyLine("-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n"), "");
    EXPECT_EQ(git::publicKeyLine("ssh-rsa A\nssh-rsa B"), "");
    ASSERT_NE(git::siteOf("ssh.dev.azure.com"), nullptr);
    EXPECT_EQ(git::siteOf("ssh.dev.azure.com")->type, git::SshKeyType::Rsa);
    EXPECT_EQ(git::siteOf("example.com"), nullptr);
}

TEST_F(GitRepo, AnSshKeyIsMadeListedAndNeverReplaced) {
    const git::SshTools tools = git::findSshTools(git_);
    if (!tools.found()) {
        GTEST_SKIP() << "no ssh";
    }
    git::NewKey key;
    key.file = base_ / "a folder" / "id_test";
    key.label = "a label, with & signs";
    ASSERT_EQ(git::checkNewKey(key), "");
    const git::Output made = git::makeKey(tools, key, {});
    ASSERT_TRUE(made.ok()) << made.err;
    const std::string secret = read(key.file);
    ASSERT_FALSE(secret.empty());

    write("../a folder/notes.pub", "ssh-ed25519 not a key\n");
    write("../a folder/notes", "x");
    const std::vector<git::SshKey> keys = git::listKeys(tools, key.file.parent_path());
    ASSERT_EQ(keys.size(), 1u);
    EXPECT_EQ(keys[0].file, key.file);
    EXPECT_EQ(keys[0].type, "ED25519");
    EXPECT_EQ(keys[0].bits, 256u);
    EXPECT_EQ(keys[0].label, key.label);
    EXPECT_EQ(keys[0].publicText.rfind("ssh-ed25519 ", 0), 0u);
    EXPECT_FALSE(keys[0].isDefaultName());

    EXPECT_NE(git::checkNewKey(key), "");
    EXPECT_FALSE(git::makeKey(tools, key, {}).ok());
    EXPECT_EQ(read(key.file), secret);
    fs::remove(key.file);
    EXPECT_NE(git::checkNewKey(key), "") << "its public half is still there";
}
