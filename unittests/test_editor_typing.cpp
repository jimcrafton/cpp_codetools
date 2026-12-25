// The editor's typing helpers (EditorTyping.h) as text transforms: Ctrl+/ comment toggling, Enter keeping the indent,
// a typed } outdenting. The keys themselves are covered by the GUI test.

#include "../extension/NativeEditControls/EditorTyping.h"

#include <lex/bob_language.h>
#include <lex/cpp_language.h>

#include <newui/piecetree.h>

#include <gtest/gtest.h>

using namespace CodeToolsVsix;

namespace {

std::wstring applyEdit(const std::wstring& text, const TypingEdit& edit) {
    if (!edit.changes) {
        return text;
    }
    return text.substr(0, edit.start) + edit.replacement + text.substr(edit.start + edit.length);
}

}  // namespace

TEST(EditorTyping, TheIndentUnitFollowsTheFile) {
    EXPECT_EQ(indentUnitFor(L"a\n\tb\n"), L"\t");
    EXPECT_EQ(indentUnitFor(L"a\n  b\n\tc\n"), L"    ");
    EXPECT_EQ(indentUnitFor(L"flat\n"), L"    ");
}

TEST(EditorTyping, CtrlSlashCommentsTheSelectedLinesAtTheirCommonIndent) {
    const std::wstring text = L"x\n    a := 1;\n\n        b := 2;\ny\n";
    const std::size_t start = text.find(L"a :=");
    const std::size_t end = text.find(L"y");   // ends at a line start: that line is out
    const TypingEdit edit = toggleLineComment(text, start, end, L"#");
    ASSERT_TRUE(edit.changes);
    const std::wstring commented = applyEdit(text, edit);
    EXPECT_EQ(commented, L"x\n    # a := 1;\n\n    #     b := 2;\ny\n");
    EXPECT_EQ(commented.substr(edit.anchor, edit.caret - edit.anchor), L"    # a := 1;\n\n    #     b := 2;");

    // Again: every non-blank line has it, so it comes off (with the one space after it).
    const TypingEdit back = toggleLineComment(commented, edit.anchor, edit.caret, L"#");
    EXPECT_EQ(applyEdit(commented, back), text);
}

TEST(EditorTyping, ALoneCaretKeepsItsPlaceInTheText) {
    const std::wstring text = L"  int x;\r\nint y;\r\n";
    const std::size_t caret = text.find(L"x");
    const TypingEdit edit = toggleLineComment(text, caret, caret, L"//");
    const std::wstring commented = applyEdit(text, edit);
    EXPECT_EQ(commented, L"  // int x;\r\nint y;\r\n");
    EXPECT_EQ(edit.anchor, edit.caret);
    EXPECT_EQ(commented[edit.caret], L'x');

    const TypingEdit back = toggleLineComment(commented, edit.caret, edit.caret, L"//");
    EXPECT_EQ(applyEdit(commented, back), text);
    EXPECT_EQ(text[back.caret], L'x');

    // A mixed block (one line commented, one not) gets commented; blank lines alone do nothing.
    EXPECT_EQ(applyEdit(L"// a\nb\n", toggleLineComment(L"// a\nb\n", 0, 6, L"//")), L"// // a\n// b\n");
    EXPECT_FALSE(toggleLineComment(L"\n   \n", 0, 4, L"#").changes);
}

TEST(EditorTyping, EnterKeepsTheIndentAndOpensABlockAfterABrace) {
    const std::wstring text = L"    a := 1;";
    TypingEdit edit = newlineWithIndent(text, text.size(), text.size());
    EXPECT_EQ(applyEdit(text, edit), L"    a := 1;\n    ");
    EXPECT_EQ(edit.caret, applyEdit(text, edit).size());

    const std::wstring open = L"    msg f {";
    edit = newlineWithIndent(open, open.size(), open.size());
    EXPECT_EQ(applyEdit(open, edit), L"    msg f {\n        ");

    // Between { and }: the } goes to its own line at the outer indent, the caret between.
    const std::wstring pair = L"\tif x {  }";
    const std::size_t at = pair.find(L"{") + 1;
    edit = newlineWithIndent(pair, at, at);
    const std::wstring split = applyEdit(pair, edit);
    EXPECT_EQ(split, L"\tif x {\n\t\t\n\t}");
    EXPECT_EQ(split.substr(0, edit.caret), L"\tif x {\n\t\t");

    // A selection is replaced; a caret inside the indent keeps only the indent before it.
    EXPECT_EQ(applyEdit(L"  ab", newlineWithIndent(L"  ab", 2, 4)), L"  \n  ");
    EXPECT_EQ(applyEdit(L"    x", newlineWithIndent(L"    x", 2, 2)), L"  \n  x");

    // The file's own line break.
    EXPECT_EQ(lineBreakFor(L"a\r\nb"), L"\r\n");
    EXPECT_EQ(lineBreakFor(L"a\rb"), L"\r");
    EXPECT_EQ(lineBreakFor(L"ab"), L"\n");
    const std::wstring crlf = L"x {}\r\n";
    edit = newlineWithIndent(crlf, 3, 3);
    EXPECT_EQ(applyEdit(crlf, edit), L"x {\r\n    \r\n}\r\n");
    EXPECT_EQ(edit.caret, 9u);
}

TEST(EditorTyping, EnterInASnapshotIsTheSameAsInAString) {
    std::wstring text = L"class A {\r\n\tint a;\r\n    f( ) { }\r\n  x\ry\n";
    text.insert(9, std::wstring(3000, L'/'));   // further than one stretch of it
    text += std::wstring(1500, L' ') + L"{  }";
    const newui::text::PieceTree tree(std::u16string(text.begin(), text.end()));
    for (std::size_t at = 0; at <= text.size(); ++at) {
        const std::size_t end = at + 2 <= text.size() && at % 3 == 0 ? at + 2 : at;
        const TypingEdit expected = newlineWithIndent(text, at, end);
        const TypingEdit edit = newlineWithIndent(tree, at, end);
        ASSERT_EQ(edit.replacement, expected.replacement) << at;
        ASSERT_EQ(edit.start, expected.start) << at;
        ASSERT_EQ(edit.length, expected.length) << at;
        ASSERT_EQ(edit.caret, expected.caret) << at;
        const std::size_t lineStart = at == 0 ? std::wstring::npos : text.find_last_of(L"\r\n", at - 1);
        const std::size_t from = lineStart == std::wstring::npos ? 0 : lineStart + 1;
        ASSERT_EQ(onlyIndentBefore(tree, at), text.substr(from, at - from).find_first_not_of(L" \t") == std::wstring::npos) << at;
    }
}

TEST(EditorTyping, ATypedClosingBraceLinesUpWithItsOpeningLine) {
    const std::wstring text = L"class A {\n    msg f {\n        x;\n        }";
    TypingEdit edit = outdentClosingBrace(text, text.size() - 1);
    EXPECT_EQ(applyEdit(text, edit), L"class A {\n    msg f {\n        x;\n    }");
    EXPECT_EQ(edit.caret, applyEdit(text, edit).size());

    const std::wstring outer = L"class A {\n    msg f { }\n    }";
    EXPECT_EQ(applyEdit(outer, outdentClosingBrace(outer, outer.size() - 1)), L"class A {\n    msg f { }\n}");

    // Not alone on its line, already lined up, or no { and no indent to take off: nothing.
    EXPECT_FALSE(outdentClosingBrace(L"{\n    x }", 8).changes);
    EXPECT_FALSE(outdentClosingBrace(L"{\n}", 2).changes);
    EXPECT_FALSE(outdentClosingBrace(L"}", 0).changes);
    EXPECT_EQ(applyEdit(L"x\n    }", outdentClosingBrace(L"x\n    }", 6)), L"x\n}");
}

TEST(EditorTyping, BracesInStringsAndCommentsDoNotCountWithTheLanguagesTokens) {
    // C++: a { in a string and one in a comment, between the real one and the typed }.
    const std::wstring cpp = L"void f() {\n    s = \"{\";  // {\n    /* { */\n        }";
    TypingEdit edit = outdentClosingBrace(cpp, cpp.size() - 1, &lex::cppLanguage());
    EXPECT_EQ(applyEdit(cpp, edit), L"void f() {\n    s = \"{\";  // {\n    /* { */\n}");
    // Counting every brace gets it wrong: that is what the tokens fix.
    EXPECT_NE(applyEdit(cpp, outdentClosingBrace(cpp, cpp.size() - 1)), applyEdit(cpp, edit));

    // bob: # and #{ }# comments, a string, an interpolation.
    const std::wstring bob = L"class A {\n    msg f {\n        s := \"{ \\(x) }\"; # }\n        #{ } }#\n        }";
    edit = outdentClosingBrace(bob, bob.size() - 1, &lex::bobLanguage());
    EXPECT_EQ(applyEdit(bob, edit), L"class A {\n    msg f {\n        s := \"{ \\(x) }\"; # }\n        #{ } }#\n    }");

    // A } typed inside a comment changes nothing (counting would outdent it).
    const std::wstring inComment = L"{\n#{\n    }";
    EXPECT_FALSE(outdentClosingBrace(inComment, inComment.size() - 1, &lex::bobLanguage()).changes);
    EXPECT_TRUE(outdentClosingBrace(inComment, inComment.size() - 1).changes);
    const std::wstring inCppComment = L"{\n/*\n    }";
    EXPECT_FALSE(outdentClosingBrace(inCppComment, inCppComment.size() - 1, &lex::cppLanguage()).changes);
}
