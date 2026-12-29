// Find in files without its UI (ide/FileSearch): the globs, the matching, what is skipped, unsaved texts.

#include <FileSearch.h>

#include <paths/paths.h>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

using codetools::FileSearch;
using codetools::GlobFilter;
using codetools::TextMatcher;
namespace fs = std::filesystem;

namespace {

std::vector<std::wstring> touched;
std::mutex touchedMutex;

struct Folder {
    fs::path root;
    Folder() {
        static int made = 0;
        root = fs::canonical(fs::temp_directory_path()) / ("codetools_search_" + std::to_string(std::hash<std::string>{}(
                   ::testing::UnitTest::GetInstance()->current_test_info()->name())) + "_" + std::to_string(++made));
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "open");
        fs::create_directories(root / "elsewhere");
    }
    ~Folder() {
        std::error_code ec;
        fs::remove(root / "open" / "way", ec);   // a junction itself, not its target
        fs::remove_all(root, ec);
    }
    void write(const std::string& name, const std::string& text) const {
        const fs::path path = root / "open" / fs::u8path(name);
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }
    FileSearch::Query query(const std::string& what) const {
        FileSearch::Query q;
        q.folder = (root / "open").u8string();
        q.what.text = what;
        q.skips = [](const std::string& name, bool folder) { return folder ? name == "build" : fs::path(name).extension() == ".obj"; };
        return q;
    }
};

struct Result {
    std::vector<FileSearch::File> files;
    FileSearch::Progress progress;
    // "a.h:2:5 b.h:1:1"
    std::string places(const Folder& folder) const {
        std::string out;
        for (const FileSearch::File& file : files) {
            for (const FileSearch::Match& match : file.matches) {
                out += (out.empty() ? "" : " ") + fs::relative(fs::u8path(file.path), folder.root / "open").generic_u8string() + ":" +
                       std::to_string(match.line) + ":" + std::to_string(match.column);
            }
        }
        return out;
    }
};

Result search(const FileSearch::Query& query) {
    Result result;
    const std::atomic<bool> cancel{ false };
    result.progress = FileSearch(query).run(cancel, [&](std::vector<FileSearch::File> found, const FileSearch::Progress&) {
        for (FileSearch::File& file : found) {
            result.files.push_back(std::move(file));
        }
    });
    return result;
}

std::vector<std::string> found(const std::string& text, const std::string& what, bool matchCase, bool wholeWord, bool regex) {
    TextMatcher matcher;
    std::string error;
    if (!matcher.set({ what, matchCase, wholeWord, regex }, error)) {
        return { "error" };
    }
    std::vector<std::string> out;
    for (const TextMatcher::Place& place : matcher.find(text, 100)) {
        out.push_back(std::to_string(place.offset) + "+" + text.substr(place.offset, place.length));
    }
    return out;
}

using Strings = std::vector<std::string>;

}  // namespace

TEST(GlobFilter, NamesFitInAnyFolderAndPathsFromTheRoot) {
    const GlobFilter code("*.h; *.CPP");
    EXPECT_TRUE(code.accepts("a.h"));
    EXPECT_TRUE(code.accepts("src/deep/B.cpp"));
    EXPECT_FALSE(code.accepts("a.hpp"));
    EXPECT_FALSE(code.accepts("a.h/readme.txt"));
    const GlobFilter one("src/*.h");
    EXPECT_TRUE(one.accepts("src/a.h"));
    EXPECT_FALSE(one.accepts("src/in/a.h"));
    EXPECT_FALSE(one.accepts("other/src/a.h"));
    const GlobFilter deep("src/**/*.h, **/test?.cpp");
    EXPECT_TRUE(deep.accepts("src/a.h"));
    EXPECT_TRUE(deep.accepts("src/in/deep/a.h"));
    EXPECT_TRUE(deep.accepts("x/test1.cpp"));
    EXPECT_TRUE(deep.accepts("test1.cpp"));
    EXPECT_FALSE(deep.accepts("x/mytest1.cpp"));
    EXPECT_TRUE(GlobFilter("").accepts("anything"));
    EXPECT_TRUE(GlobFilter(" ; ").accepts("anything"));
}

TEST(GlobFilter, AnExclamationMarkLeavesOut) {
    const GlobFilter filter("*.h; !build/**; !*_gen.h; !tests; !docs/");
    EXPECT_TRUE(filter.accepts("src/a.h"));
    EXPECT_FALSE(filter.accepts("build/a.h"));
    EXPECT_FALSE(filter.accepts("src/a_gen.h"));
    EXPECT_FALSE(filter.accepts("src/a.cpp"));
    EXPECT_TRUE(filter.leavesOutFolder("build"));
    EXPECT_TRUE(filter.leavesOutFolder("src/tests"));
    EXPECT_TRUE(filter.leavesOutFolder("docs"));
    EXPECT_FALSE(filter.leavesOutFolder("src"));
    EXPECT_FALSE(filter.leavesOutFolder("builds"));
    EXPECT_TRUE(GlobFilter("!*.md").accepts("a.h"));   // only left out: all others
}

TEST(TextMatcher, CaseAndWholeWords) {
    const std::string text = "Area area areas _area AREA";
    EXPECT_EQ(found(text, "area", true, false, false), (Strings{ "5+area", "10+area", "17+area" }));
    EXPECT_EQ(found(text, "area", false, false, false).size(), 5u);
    EXPECT_EQ(found(text, "area", false, true, false), (Strings{ "0+Area", "5+area", "22+AREA" }));
    EXPECT_EQ(found("aaaa", "aa", true, false, false), (Strings{ "0+aa", "2+aa" }));
    EXPECT_EQ(found("one\r\ntwo", "\r\n", true, false, false).size(), 1u);
    EXPECT_EQ(found("x", "", true, false, false), (Strings{ "error" }));
}

TEST(TextMatcher, LettersOutsideAscii) {
    const std::string upper = "\xC3\x84pfel";   // A umlaut
    const std::string lower = "\xC3\xA4pfel";
    EXPECT_EQ(found("x " + upper, lower, false, false, false), (Strings{ "2+" + upper }));
    EXPECT_TRUE(found("x " + upper, lower, true, false, false).empty());
    EXPECT_TRUE(found(upper, "pfel", false, true, false).empty());   // the umlaut is a letter
    EXPECT_EQ(found("\xF0\x9F\x98\x80 area", "ar.a", false, false, true), (Strings{ "5+area" }));   // after a pair in UTF-16
}

TEST(TextMatcher, RegularExpressionsMatchWithinALine) {
    EXPECT_EQ(found("int a1;\r\nint b22;\n", "[ab]\\d+", true, false, true), (Strings{ "4+a1", "13+b22" }));
    EXPECT_EQ(found("one\r\ntwo\r\n", "o$|^t", true, false, true), (Strings{ "5+t", "7+o" }));
    EXPECT_TRUE(found("abc", "x*", true, false, true).empty());   // empty matches don't count
    EXPECT_EQ(found("a", "(", true, false, true), (Strings{ "error" }));
    EXPECT_EQ(found("Foo foo", "FOO", false, false, true).size(), 2u);
}

TEST(TextMatcher, AReplacementMayUseTheGroups) {
    TextMatcher matcher;
    std::string error;
    const std::string text = "x\nset(a, b) set(c, d)\n";
    ASSERT_TRUE(matcher.set({ "set\\((\\w), (\\w)\\)", true, false, true }, error));
    const auto places = matcher.find(text, 10);
    ASSERT_EQ(places.size(), 2u);
    EXPECT_EQ(matcher.replacement(text, places[1], "put($2, $1)"), "put(d, c)");
    ASSERT_TRUE(matcher.set({ "set", true, false, false }, error));
    EXPECT_EQ(matcher.replacement(text, matcher.find(text, 10)[0], "$1"), "$1");
}

TEST(FileSearch, FindsInTheFilesInOrderWithTheirLines) {
    Folder folder;
    folder.write("b.h", "int x;\n\tint area = area;\n");
    folder.write("a.cpp", "area\n");
    folder.write("sub/c.h", "\xEF\xBB\xBF" "area\n");
    folder.write("build/out.h", "area\n");
    folder.write(".git/config", "area\n");
    folder.write("a.obj", "area\n");
    const Result result = search(folder.query("area"));
    EXPECT_EQ(result.places(folder), "a.cpp:1:1 b.h:2:6 b.h:2:13 sub/c.h:1:1");
    EXPECT_EQ(result.progress.searched, 3u);
    EXPECT_EQ(result.progress.files, 3u);
    const FileSearch::Match& match = result.files[1].matches[1];
    EXPECT_EQ(match.lineText, "int area = area;");
    EXPECT_EQ(match.markAt, 11u);
    EXPECT_EQ(match.markLength, 4u);
    FileSearch::Query globbed = folder.query("area");
    globbed.globs = "*.h; !sub/**";
    EXPECT_EQ(search(globbed).places(folder), "b.h:2:6 b.h:2:13");
}

TEST(FileSearch, SkipsBinaryAndLargeFilesAndSaysHowMany) {
    Folder folder;
    folder.write("binary.dat", std::string("area\0area", 9));
    folder.write("late.dat", std::string(FileSearch::kBinaryLook, 'x') + std::string("\0 area", 6));   // past where it looks
    folder.write("large.txt", std::string(3000, 'x') + "area");
    folder.write("small.txt", "area");
    FileSearch::Query query = folder.query("area");
    EXPECT_EQ(search(query).places(folder), "large.txt:1:3001 late.dat:1:8195 small.txt:1:1");
    query.maxBytes = 2000;
    const Result result = search(query);
    EXPECT_EQ(result.places(folder), "small.txt:1:1");
    EXPECT_EQ(result.progress.tooLarge, 2u);
    EXPECT_EQ(result.progress.binary, 1u);
    EXPECT_EQ(result.progress.skipped(query.maxBytes), "1 binary, 2 over 2000 bytes");
}

TEST(FileSearch, NeverFollowsALinkOutOfTheFolder) {
    Folder folder;
    folder.write("in.txt", "area");
    std::ofstream(folder.root / "elsewhere" / "secret.txt") << "area";
    const std::string command = "cmd /c mklink /J \"" + (folder.root / "open" / "way").string() + "\" \"" + (folder.root / "elsewhere").string() + "\" >nul";
    ASSERT_EQ(std::system(command.c_str()), 0);
    ASSERT_TRUE(fs::exists(folder.root / "open" / "way" / "secret.txt"));
    const Result result = search(folder.query("area"));
    EXPECT_EQ(result.places(folder), "in.txt:1:1");
    EXPECT_EQ(result.progress.links, 1u);
    const std::atomic<bool> cancel{ false };
    EXPECT_EQ(FileSearch(folder.query("")).list(10, cancel), (Strings{ "in.txt" }));
}

TEST(FileSearch, AFolderOnAnotherComputerIsRefusedUntouched) {
    touched.clear();
    const paths::TouchObserver before = paths::setTouchObserver([](const std::wstring& path) {
        const std::lock_guard<std::mutex> lock(touchedMutex);
        touched.push_back(path);
    });
    Folder folder;
    FileSearch::Query query = folder.query("area");
    query.folder = "\\\\nowhere.invalid\\share";
    const Result result = search(query);
    paths::setTouchObserver(before);
    EXPECT_FALSE(result.progress.error.empty());
    EXPECT_EQ(result.progress.searched, 0u);
    for (const std::wstring& path : touched) {
        EXPECT_EQ(path.find(L"nowhere.invalid"), std::wstring::npos);
    }
}

TEST(FileSearch, UnsavedTextsAreSearchedInsteadOfTheDisk) {
    Folder folder;
    folder.write("a.txt", "area");
    folder.write("b.txt", "nothing");
    FileSearch::Query query = folder.query("area");
    const auto add = [&](const std::string& name, const std::string& text) {
        const std::string path = (folder.root / "open" / name).u8string();
        query.open[FileSearch::keyOf(path)] = { path, std::make_shared<const std::string>(text) };
    };
    add("a.txt", "gone");
    add("b.txt", "one\narea");
    add("new.txt", "area, not saved yet");
    EXPECT_EQ(search(query).places(folder), "b.txt:2:1 new.txt:1:1");
}

TEST(FileSearch, StopsAtTheLimitAndWhenCancelled) {
    Folder folder;
    folder.write("a.txt", "x x x");
    folder.write("b.txt", "x x x");
    FileSearch::Query query = folder.query("x");
    query.maxMatches = 4;
    const Result cut = search(query);
    EXPECT_TRUE(cut.progress.cut);
    EXPECT_EQ(cut.progress.matches, 4u);
    query.maxMatches = 100;
    EXPECT_FALSE(search(query).progress.cut);
    const std::atomic<bool> cancel{ true };
    const FileSearch::Progress stopped = FileSearch(query).run(cancel, [](std::vector<FileSearch::File>, const FileSearch::Progress&) {});
    EXPECT_TRUE(stopped.cancelled);
    EXPECT_EQ(stopped.matches, 0u);
}

TEST(FileSearch, ALongLineIsCutAroundTheMatch) {
    Folder folder;
    folder.write("a.txt", std::string(5000, 'y') + "area" + std::string(5000, 'z'));
    const Result result = search(folder.query("area"));
    ASSERT_EQ(result.files.size(), 1u);
    const FileSearch::Match& match = result.files[0].matches[0];
    EXPECT_LE(match.lineText.size(), FileSearch::kMaxLine);
    EXPECT_EQ(match.lineText.substr(match.markAt, match.markLength), "area");
    EXPECT_EQ(match.column, 5001u);
}

TEST(FileSearch, BytesThatAreNotUtf8AreShownAsQuestionMarks) {
    EXPECT_EQ(FileSearch::valid("caf\xE9 x"), "caf? x");
    EXPECT_EQ(FileSearch::valid("caf\xC3\xA9"), "caf\xC3\xA9");
}
