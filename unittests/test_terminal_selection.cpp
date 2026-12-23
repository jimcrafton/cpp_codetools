// What is selected in a terminal (ide/terminal/TerminalSelection.h).
#include <terminal/TerminalSelection.h>

#include <gtest/gtest.h>

#include <string>

using namespace codetools;
using Unit = TerminalSelection::Unit;

namespace {

std::string pick(const TerminalGrid& grid, Unit unit, std::size_t line, float column) {
    TerminalSelection selection;
    selection.begin(grid, line, column, unit);
    return selection.text(grid);
}

std::string drag(const TerminalGrid& grid, Unit unit, std::size_t line, float column, std::size_t toLine, float toColumn) {
    TerminalSelection selection;
    selection.begin(grid, line, column, unit);
    selection.extend(grid, toLine, toColumn);
    return selection.text(grid);
}

} // namespace

TEST(TerminalSelection, CharactersEitherWay) {
    TerminalGrid grid({10, 3});
    grid.write("abcdef\r\nghi");
    EXPECT_EQ(drag(grid, Unit::Character, 0, 1.4f, 0, 3.6f), "bcd") << "from the nearest gap to the nearest gap";
    EXPECT_EQ(drag(grid, Unit::Character, 0, 3.6f, 0, 1.4f), "bcd");
    EXPECT_EQ(drag(grid, Unit::Character, 0, 4.0f, 1, 2.0f), "ef\ngh");
    EXPECT_EQ(drag(grid, Unit::Character, 1, 2.0f, 0, 4.0f), "ef\ngh");
    EXPECT_EQ(drag(grid, Unit::Character, 1, -3.0f, 99, 99.0f), "ghi\n") << "held to what there is";
    EXPECT_EQ(pick(grid, Unit::Character, 0, 2.0f), "");
    TerminalSelection none;
    EXPECT_FALSE(none.range(grid));
}

TEST(TerminalSelection, Words) {
    TerminalGrid grid({40, 2});
    grid.write("see src/a-b.cpp(12): \"x y\"  end");
    EXPECT_EQ(pick(grid, Unit::Word, 0, 7.5f), "src/a-b.cpp");
    EXPECT_EQ(pick(grid, Unit::Word, 0, 16.5f), "12");
    EXPECT_EQ(pick(grid, Unit::Word, 0, 0.0f), "see");
    EXPECT_EQ(pick(grid, Unit::Word, 0, 30.0f), "end");
    EXPECT_EQ(drag(grid, Unit::Word, 0, 7.5f, 0, 1.0f), "see src/a-b.cpp") << "whole words at both ends";
    EXPECT_EQ(drag(grid, Unit::Word, 0, 1.0f, 0, 7.5f), "see src/a-b.cpp");
}

TEST(TerminalSelection, WordsAndLinesGoOverAWrap) {
    TerminalGrid grid({5, 4});
    grid.write("a bcdefghijk l\r\nnext");
    EXPECT_EQ(pick(grid, Unit::Word, 1, 2.0f), "bcdefghijk");
    EXPECT_EQ(pick(grid, Unit::Word, 0, 3.0f), "bcdefghijk");
    EXPECT_EQ(pick(grid, Unit::Word, 2, 1.0f), "bcdefghijk");
    EXPECT_EQ(pick(grid, Unit::Line, 1, 0.0f), "a bcdefghijk l");
    EXPECT_EQ(drag(grid, Unit::Line, 3, 0.0f, 2, 0.0f), "a bcdefghijk l\nnext");
}

TEST(TerminalSelection, WideCharactersAreWhole) {
    const std::string ri = "\xE6\x97\xA5";
    TerminalGrid grid({10, 2});
    grid.write("a" + ri + ri + "b c");
    EXPECT_EQ(drag(grid, Unit::Character, 0, 2.0f, 0, 4.0f), ri + ri);
    EXPECT_EQ(pick(grid, Unit::Word, 0, 2.5f), "a" + ri + ri + "b");
}

TEST(TerminalSelection, StaysOnItsTextAndEndsWithIt) {
    TerminalGrid grid({10, 2}, 3);
    grid.write("one\r\ntwo");
    TerminalSelection selection;
    selection.begin(grid, 0, 0.0f, Unit::Word);
    selection.extend(grid, 1, 0.0f);
    for (int i = 0; i < 3; ++i) {
        grid.write("\r\nmore");
        EXPECT_EQ(selection.text(grid), "one\ntwo");
    }
    grid.write("\r\nmore");
    EXPECT_EQ(selection.text(grid), "two") << "its first line has left the scrollback";
    grid.write("\r\nmore\x1b[3J");
    EXPECT_FALSE(selection.range(grid));
}

TEST(TerminalSelection, AllLeavesTheEmptyScreenOut) {
    TerminalGrid grid({10, 3});
    grid.write("1\r\n2\r\n3\r\n4\r\n5\x1b[2J\x1b[Hlast");
    TerminalSelection selection;
    selection.selectAll(grid);
    EXPECT_EQ(selection.text(grid), "1\n2\nlast");
}
