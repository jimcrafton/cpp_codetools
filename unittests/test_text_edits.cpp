// What edit_document and codetools.Document change and read (ide/hosts/TextEdits).

#include <hosts/TextEdits.h>

#include <gtest/gtest.h>

using codetools::planEdit;
using codetools::readLines;
using scripting::DocumentEdit;
using scripting::HostError;

namespace {

DocumentEdit replaceText(const std::string& from, const std::string& to, bool all = false) {
    DocumentEdit edit;
    edit.oldText = from;
    edit.newText = to;
    edit.replaceAll = all;
    return edit;
}

DocumentEdit replaceRange(long long line, long long column, long long endLine, long long endColumn, const std::string& to) {
    DocumentEdit edit;
    edit.newText = to;
    edit.line = line;
    edit.column = column;
    edit.endLine = endLine;
    edit.endColumn = endColumn;
    return edit;
}

std::string failure(const std::wstring& text, const DocumentEdit& edit) {
    try {
        planEdit(text, edit);
    } catch (const HostError& e) {
        return e.what();
    }
    return "no error";
}

std::wstring applied(std::wstring text, const DocumentEdit& edit) {
    const codetools::TextReplacement plan = planEdit(text, edit);
    for (auto range = plan.ranges.rbegin(); range != plan.ranges.rend(); ++range) {
        text.replace(range->first, range->second, plan.newText);
    }
    return text;
}

}  // namespace

TEST(TextEdits, OldTextMustOccurOnceUnlessAll) {
    EXPECT_EQ(applied(L"one two", replaceText("two", "2")), L"one 2");
    EXPECT_EQ(failure(L"a a a", replaceText("a", "b")), "oldText occurs 3 times; give more context or replaceAll");
    EXPECT_EQ(applied(L"a a a", replaceText("a", "bb", true)), L"bb bb bb");
    EXPECT_EQ(failure(L"a", replaceText("z", "b")), "the text to replace was not found: \"z\"");
    EXPECT_EQ(failure(L"a", replaceText("first\nsecond", "b")), "the text to replace was not found: \"first...\"");
    EXPECT_EQ(failure(L"a", replaceText(std::string(80, 'x'), "b")), "the text to replace was not found: \"" + std::string(60, 'x') + "...\"");
    EXPECT_EQ(failure(L"a", replaceText("", "b")), "oldText is empty");
}

TEST(TextEdits, ACrlfDocumentKeepsItsLineEnds) {
    EXPECT_EQ(applied(L"a\r\nb\r\nc", replaceText("a\nb", "x\ny\nz")), L"x\r\ny\r\nz\r\nc");
    EXPECT_EQ(applied(L"a\nb", replaceText("b", "x\ny")), L"a\nx\ny");
}

TEST(TextEdits, ARangeEndsBeforeItsEndAndAColumnPastTheLineIsItsEnd) {
    EXPECT_EQ(applied(L"abc\r\ndef", replaceRange(1, 2, 1, 3, "X")), L"aXc\r\ndef");
    EXPECT_EQ(applied(L"abc\r\ndef", replaceRange(1, 99, 1, 99, "!")), L"abc!\r\ndef");
    EXPECT_EQ(applied(L"abc\r\ndef", replaceRange(1, 4, 2, 1, " ")), L"abc def");
    const std::string bad = "give oldText, or a valid range line/column..endLine/endColumn";
    EXPECT_EQ(failure(L"abc", replaceRange(2, 1, 2, 1, "x")), bad);
    EXPECT_EQ(failure(L"abc", replaceRange(0, 1, 1, 1, "x")), bad);
    EXPECT_EQ(failure(L"abc", replaceRange(1, 3, 1, 1, "x")), bad);
    DocumentEdit insert;   // no end: an insertion
    insert.newText = "x";
    insert.line = 1;
    insert.column = 2;
    EXPECT_EQ(applied(L"abc", insert), L"axbc");
}

TEST(TextEdits, ReadsLinesWithTheirNumbers) {
    EXPECT_EQ(readLines(L"a\r\nb\r\nc", 1, std::nullopt, false).text, L"a\nb\nc");
    const codetools::TextLines middle = readLines(L"a\r\nb\r\nc", 2, 2, true);
    EXPECT_EQ(middle.text, L"2\tb\n");
    EXPECT_EQ(middle.lineCount, 3u);
    EXPECT_EQ(readLines(L"a\nb", -5, 99, false).endLine, 2u);
    EXPECT_EQ(readLines(L"a\nb", 7, std::nullopt, false).text, L"");
    EXPECT_EQ(readLines(L"a\nb", 1, 0, false).text, L"");
}
