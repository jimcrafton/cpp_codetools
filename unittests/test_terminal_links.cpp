// Places in files named by a terminal's output (ide/terminal/TerminalLinks.h).
#include <terminal/TerminalLinks.h>

#include <gtest/gtest.h>

#include <set>
#include <string>
#include <vector>

using namespace codetools;

namespace {

// "file|line|column|text of the link", or "" for none, at the first `under` in the grid's first line.
std::string link(const std::string& output, const std::string& under, const std::set<std::string>& files, std::size_t columns = 200) {
    TerminalGrid grid({columns, 10});
    grid.write(output);
    const std::size_t at = output.find(under);
    const auto found = terminalLinkAt(grid, {at / columns, at % columns}, [&](const std::string& path, const std::string&) {
        return files.count(path) != 0 ? path : std::string();
    });
    if (!found) {
        return {};
    }
    return found->file + "|" + std::to_string(found->line) + "|" + std::to_string(found->column) + "|" + grid.text(found->from, found->to);
}

} // namespace

TEST(TerminalLinks, TheFormsToolsPrint) {
    const std::set<std::string> files = {"C:\\code\\a.cpp", "src/a.cpp", "C:/my code/a b.cpp", "x.ps1"};
    EXPECT_EQ(link("C:\\code\\a.cpp(12,3): error C2065: 'x'", "code", files), "C:\\code\\a.cpp|12|3|C:\\code\\a.cpp(12,3)");
    EXPECT_EQ(link("C:\\code\\a.cpp(12): error: Expected", "12", files), "C:\\code\\a.cpp|12|0|C:\\code\\a.cpp(12)");
    EXPECT_EQ(link("C:\\code\\a.cpp(12,3,12,9): warning", "a.cpp", files), "C:\\code\\a.cpp|12|3|C:\\code\\a.cpp(12,3,12,9)");
    EXPECT_EQ(link("1>C:\\code\\a.cpp(5): note", "C:", files), "C:\\code\\a.cpp|5|0|C:\\code\\a.cpp(5)");
    EXPECT_EQ(link("src/a.cpp:12:3: error: no", "src", files), "src/a.cpp|12|3|src/a.cpp:12:3");
    EXPECT_EQ(link("In file included from src/a.cpp:7,", "a.cpp", files), "src/a.cpp|7|0|src/a.cpp:7");
    EXPECT_EQ(link("  at f (src/a.cpp:7)", "a.cpp", files), "src/a.cpp|7|0|src/a.cpp:7");
    EXPECT_EQ(link("error: src/a.cpp:7", "a.cpp", files), "src/a.cpp|7|0|src/a.cpp:7");
    EXPECT_EQ(link("see C:/my code/a b.cpp:4 now", "code", files), "C:/my code/a b.cpp|4|0|C:/my code/a b.cpp:4");
    EXPECT_EQ(link("At x.ps1:2 char:5", "x.ps1", files), "x.ps1|2|0|x.ps1:2");
}

TEST(TerminalLinks, OnlyUnderThePointerAndOnlyFilesThatAreThere) {
    const std::set<std::string> files = {"a.cpp", "b.cpp"};
    EXPECT_EQ(link("a.cpp(1) b.cpp(2)", "b.cpp", files), "b.cpp|2|0|b.cpp(2)");
    EXPECT_EQ(link("a.cpp(1) b.cpp(2)", "a.cpp", files), "a.cpp|1|0|a.cpp(1)");
    EXPECT_EQ(link("a.cpp(1) then", "then", files), "");
    EXPECT_EQ(link("from a.cpp(1)", "from", files), "") << "before it";
    EXPECT_EQ(link("c.cpp(1)", "c.cpp", files), "");
    EXPECT_EQ(link("a.cpp and more", "a.cpp", files), "") << "no line";
    EXPECT_EQ(link("a.cpp(0) a.cpp(x) a.cpp:12x", "a.cpp(0", files), "");
    EXPECT_EQ(link("a.cpp(99999999999999999999999)", "a.cpp", files), "");
    EXPECT_EQ(link("12:30:45 done", "30", files), "");
}

TEST(TerminalLinks, OverAWrapAndAfterWideCharacters) {
    EXPECT_EQ(link("see src/longname.cpp(123,4): error", "123", {"src/longname.cpp"}, 10), "src/longname.cpp|123|4|src/longname.cpp(123,4)");
    TerminalGrid grid({40, 3});
    grid.write("\xE6\x97\xA5\xE6\x97\xA5 \xE6\x97\xA5.cpp(3)");
    const auto found = terminalLinkAt(grid, {0, 6}, [](const std::string& path, const std::string&) {
        return path == "\xE6\x97\xA5.cpp" ? path : std::string();
    });
    ASSERT_TRUE(found) << "on the right half of a wide character";
    EXPECT_EQ(found->from.column, 5u);
    EXPECT_EQ(found->to.column, 14u);
}

TEST(TerminalLinks, TheDirectoryIsThePromptsAbove) {
    TerminalGrid grid({60, 10});
    grid.write("PS C:\\one> cd two\r\nPS C:\\one\\two> cl a.cpp\r\na.cpp(1)\r\nC:\\cmd dir>dir\r\nb.cpp(2)\r\nC:\\x\\y.cpp(1): x->y\r\nb.cpp(2)");
    EXPECT_EQ(promptDirectory(grid, 0), "C:\\one");
    EXPECT_EQ(promptDirectory(grid, 2), "C:\\one\\two");
    EXPECT_EQ(promptDirectory(grid, 4), "C:\\cmd dir");
    EXPECT_EQ(promptDirectory(grid, 6), "C:\\cmd dir") << "a compiler's line is not a prompt";
    TerminalGrid none({20, 2});
    none.write("$ ls");
    EXPECT_EQ(promptDirectory(none, 1), "");
    std::vector<std::string> asked;
    terminalLinkAt(grid, {2, 1}, [&](const std::string& path, const std::string& directory) {
        asked.push_back(directory + "|" + path);
        return std::string();
    });
    EXPECT_EQ(asked, (std::vector<std::string>{"C:\\one\\two|a.cpp"}));
}
