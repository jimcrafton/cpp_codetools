// Finding text in a terminal (ide/terminal/TerminalSearch.h).
#include <terminal/TerminalSearch.h>

#include <gtest/gtest.h>

#include <string>

using namespace codetools;

namespace {

// "line:column-line:column", newest first.
std::string found(const TerminalGrid& grid, const std::wstring& query, bool matchCase = false, std::size_t limit = 100) {
    std::string out;
    for (const TerminalMatch& m : findInTerminal(grid, query, matchCase, limit)) {
        out += (out.empty() ? "" : " ") + std::to_string(m.from.line) + ":" + std::to_string(m.from.column) + "-" + std::to_string(m.to.line) + ":" +
               std::to_string(m.to.column);
    }
    return out;
}

} // namespace

TEST(TerminalSearch, NewestFirstInEitherCase) {
    TerminalGrid grid({20, 3});
    grid.write("Error one error\r\nnone\r\nERROR");
    EXPECT_EQ(found(grid, L"error"), "2:0-2:5 0:10-0:15 0:0-0:5");
    EXPECT_EQ(found(grid, L"error", true), "0:10-0:15");
    EXPECT_EQ(found(grid, L"ERROR ONE"), "0:0-0:9");
    EXPECT_EQ(found(grid, L"error", false, 2), "2:0-2:5 0:10-0:15") << "the limit keeps the newest";
    EXPECT_EQ(found(grid, L""), "");
    EXPECT_EQ(found(grid, L"two"), "");
    EXPECT_EQ(found(grid, L"nene"), "") << "not from one line into the next";
}

TEST(TerminalSearch, OverAWrapWideCharactersAndNoOverlap) {
    TerminalGrid grid({5, 4});
    grid.write("abcdefghijkl\r\naaaa");
    EXPECT_EQ(found(grid, L"defghijk"), "0:3-2:1");
    EXPECT_EQ(found(grid, L"aa"), "3:2-3:4 3:0-3:2");
    TerminalGrid wide({12, 2});
    wide.write("x\xE6\x97\xA5\xE6\x9C\xAC \xC3\x89t\xF0\x9F\x98\x80!");
    EXPECT_EQ(found(wide, L"\u65E5\u672C"), "0:1-0:5");
    EXPECT_EQ(found(wide, L"\u00E9T"), "0:6-0:8");
    EXPECT_EQ(found(wide, L"\U0001F600!"), "0:8-0:11");
}

TEST(TerminalSearch, LinesKeepTheirNumbersWhenOthersAreDropped) {
    TerminalGrid grid({10, 2}, 3);
    grid.write("a\r\nb\r\nneedle");
    EXPECT_EQ(found(grid, L"needle"), "2:0-2:6");
    grid.write("\r\nc\r\nd\r\ne");
    ASSERT_GT(grid.droppedLines(), 0u);
    EXPECT_EQ(found(grid, L"needle"), "2:0-2:6");
}

TEST(TerminalSearch, AFullScrollback) {
    TerminalGrid grid({120, 30});
    for (int i = 0; i < 11000; ++i) {
        grid.write("C:\\code\\project\\source\\file" + std::to_string(i) + ".cpp(12,3): warning C4100: unreferenced formal parameter\r\n");
    }
    EXPECT_EQ(findInTerminal(grid, L"file10999.cpp", false, 100).size(), 1u);
    EXPECT_EQ(findInTerminal(grid, L"warning", false, 100000).size(), grid.lineCount() - 1);
}
