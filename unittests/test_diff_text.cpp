// The diff tab's text: what is in it for two versions, and what is said about re-indented lines (ide/git/DiffText).
#include "git/Declarations.h"
#include "git/DiffText.h"

#include <newui/utils.h>

#include <lex/bob_language.h>
#include <lex/cpp_language.h>
#include <lex/python_language.h>

#include <gtest/gtest.h>

using codetools::DiffText;
using codetools::DiffTexts;

namespace {

DiffText of(const std::wstring& before, const std::wstring& after, bool indentMatters = false) {
    return DiffTexts::of(before, after, {&lex::cppLanguage(), indentMatters}).unified;
}

std::string badges(const DiffText& diff) {
    std::string all;
    for (const DiffText::Badge& badge : diff.badges) {
        all += std::to_string(badge.row) + ":" + badge.text + ";";
    }
    return all;
}

std::string words(const DiffText& diff) {
    std::string all;
    for (const newui::text::TextDecoration& word : diff.words) {
        all += "[" + newui::wideToUtf8(diff.text.substr(word.start, word.length)) + "]";
    }
    return all;
}

// The rows as a patch would have them.
std::string shown(const DiffText& diff) {
    std::string all;
    for (std::size_t i = 0; i < diff.rows.size(); ++i) {
        const DiffText::Row& row = diff.rows[i];
        all += "@ -+~."[static_cast<std::size_t>(row.kind)] + newui::wideToUtf8(diff.text.substr(row.offset, diff.endOf(i) - row.offset)) + "\n";
    }
    return all;
}

// Side by side, a row a line: "old | new", each with its kind and the words marked in it.
std::string sides(const DiffTexts& texts) {
    const auto cell = [](const DiffText& diff, std::size_t i) {
        const DiffText::Row& row = diff.rows[i];
        std::wstring line = diff.text.substr(row.offset, diff.endOf(i) - row.offset);
        if (row.kind != DiffText::RowKind::Heading) {
            for (auto word = diff.words.rbegin(); word != diff.words.rend(); ++word) {
                if (word->start >= row.offset && word->start < diff.endOf(i)) {
                    line.insert(word->start - row.offset + word->length, L"]");
                    line.insert(word->start - row.offset, L"[");
                }
            }
        }
        return "@ -+~."[static_cast<std::size_t>(row.kind)] + newui::wideToUtf8(line);
    };
    std::string all;
    for (std::size_t i = 0; i < texts.before.rows.size(); ++i) {
        if (texts.before.rows[i].kind != DiffText::RowKind::Heading) {
            all += cell(texts.before, i) + " | " + cell(texts.after, i) + "\n";
        }
    }
    return all;
}

DiffTexts both(const std::wstring& before, const std::wstring& after) {
    return DiffTexts::of(before, after, {&lex::cppLanguage(), false});
}

std::string names(const std::wstring& text, const lex::Language& language) {
    std::string all;
    for (const codetools::Declaration& one : codetools::declarationsIn(text, &language)) {
        all += one.kind + " " + newui::wideToUtf8(one.name) + " " + std::to_string(one.firstLine) + "-" + std::to_string(one.lastLine) + "\n";
    }
    return all;
}

const std::string kDot = " \xC2\xB7 ";

}  // namespace

TEST(DiffText, AReindentedRunIsShownOnceWithOneBadge) {
    const DiffText diff = of(L"void f() {\n    one();\n\n    two();\n    three();\n}\n", L"void f() {\n    if (x) {\n        one();\n\n        two();\n        three();\n    }\n}\n");
    EXPECT_EQ(shown(diff), "@function  f()\n void f() {\n+    if (x) {\n~        one();\n \n~        two();\n~        three();\n+    }\n }\n");
    EXPECT_EQ(badges(diff), "0:line 2;3:indent +4" + kDot + "3 lines;");
    ASSERT_EQ(diff.changes.size(), 1u) << "a blank line among them doesn't part them";
    EXPECT_EQ(diff.tints.size(), 6u);
    EXPECT_FALSE(diff.tints[2].badge.isNull());
    EXPECT_TRUE(diff.tints[3].badge.isNull());
    EXPECT_EQ(diff.rows[2].oldNumber, 0u);
    EXPECT_EQ(diff.rows[2].newNumber, 2u);
    EXPECT_EQ(diff.rows[3].oldNumber, 2u);
    EXPECT_EQ(diff.rows[3].newNumber, 3u);
}

TEST(DiffText, EachWayToIndentHasItsBadge) {
    EXPECT_EQ(badges(of(L"\t\tone();\n", L"\tone();\n")), "1:indent -1 tab;");
    EXPECT_EQ(badges(of(L"\tone();\n", L"    one();\n")), "1:tabs to spaces;");
    EXPECT_EQ(badges(of(L"    one();\n", L"\tone();\n")), "1:spaces to tabs;");
    EXPECT_EQ(badges(of(L"  one();\n  two();\n", L"    one();\n   two();\n")), "1:indent +2;2:indent +1;");
}

TEST(DiffText, WhereIndentationCountsALineIsNeverOnlyReindented) {
    const std::wstring before = L"if x:\n    a = 1\nb = 2\n";
    const std::wstring after = L"if x:\n    a = 1\n    b = 2\n";
    const DiffText python = of(before, after, true);
    EXPECT_TRUE(python.badges.empty());
    EXPECT_EQ(shown(python), "@line 3\n if x:\n     a = 1\n-b = 2\n+    b = 2\n");
    EXPECT_EQ(words(python), "[    ]");
    EXPECT_FALSE(of(before, after).badges.empty());
    EXPECT_TRUE(DiffText::indentMattersIn("src/a.PY"));
    EXPECT_TRUE(DiffText::indentMattersIn("Makefile"));
    EXPECT_FALSE(DiffText::indentMattersIn("dir.py/a.cpp"));
}

TEST(DiffText, SpacesInsideAStringAreText) {
    const DiffText diff = of(L"auto s = R\"(\n  one\n)\";\n  two();\n", L"auto s = R\"(\n    one\n)\";\n    two();\n");
    EXPECT_NE(shown(diff).find("-  one\n+    one\n"), std::string::npos);
    EXPECT_NE(shown(diff).find("~    two();\n"), std::string::npos);
}

TEST(DiffText, ALineThatMovedAndChangedMarksOnlyItsWords) {
    const DiffText diff = of(L"f(one, two);\n", L"    f(one, six);\n");
    EXPECT_EQ(shown(diff), "@line 1\n-f(one, two);\n+    f(one, six);\n");
    EXPECT_EQ(words(diff), "[two][six]");
}

TEST(DiffText, StepsAndHeadingsFollowTheChanges) {
    const DiffText diff = of(L"1\n2\n3\n4\n5\n6\n7\n8\n9\n", L"one\n2\n3\n4\n5\n6\n7\n8\nnine\n");
    ASSERT_EQ(diff.changes.size(), 2u);
    EXPECT_NE(shown(diff).find("@line 9\n"), std::string::npos);
    EXPECT_EQ(diff.rows[diff.rowOf(1)].change, 1u);
    EXPECT_EQ(diff.changeAt(0), 0u);
    EXPECT_TRUE(of(L"a\r\n", L"a\n").changes.empty());
}

TEST(DiffText, ColorsComeFromTheWholeFileAndCopiesHaveNoHeadings) {
    // Only the whole file says that these lines are in a comment.
    const DiffText diff = of(L"/*\n\n\n\n\nint a;\n*/\n", L"/*\n\n\n\n\nint b;\n*/\n");
    ASSERT_FALSE(diff.colored.empty());
    for (const DiffText::Colored& part : diff.colored) {
        EXPECT_EQ(part.style, lex::StyleId::Comment);
    }
    const DiffText two = of(L"1\n2\n3\n4\n5\n6\n7\n8\n9\n", L"one\n2\n3\n4\n5\n6\n7\n8\nnine\n");
    const std::wstring all = two.codeIn(0, two.text.size());
    EXPECT_EQ(all, L"1\none\n2\n3\n4\n6\n7\n8\n9\nnine\n");
    EXPECT_EQ(two.codeIn(0, 3), L"");
    EXPECT_EQ(two.codeIn(two.rows[1].offset, 3), two.text.substr(two.rows[1].offset, 3));
}

TEST(Declarations, CppClassesAndFunctionsByTheirBodies) {
    EXPECT_EQ(names(LR"(#include <a>
namespace x {
const Type* Analyzer::check(const Send* send,
                            int more) const
{
    if (a) { b(); }
}
class API Shape final : public Base<int> {
public:
    Shape() : size_{1}, name_("a") { }
    ~Shape() { }
    bool operator()(int a) const { return true; }
    int area() const;
private:
    struct Part { int a = 0; };
    std::vector<int> all_{ 1, 2 };
};
template <typename T> T Box<T>::get() { return {}; }
int table[] = { 1, 2 };
auto f = [](int a) { return a; };
#if A
void one() {
#else
void two() {
#endif
}
}
TEST(Git, Works) {
}
extern "C" { int plain(void) { return 0; } }
)", lex::cppLanguage()),
              "method Analyzer::check(const Send* send, int more) const 2-6\n"
              "class Shape 7-16\n"
              "method Shape::Shape() 9-9\n"
              "method Shape::~Shape() 10-10\n"
              "method Shape::operator()(int a) const 11-11\n"
              "struct Shape::Part 14-14\n"
              "method Box<T>::get() 17-17\n"
              "function one() 21-21\n"
              "function two() 23-25\n"
              "function TEST(Git, Works) 27-28\n"
              "function plain(void) 29-29\n");
}

TEST(Declarations, BobAndPython) {
    EXPECT_EQ(names(L"program p, 0.1.0\n{\n    class Device {\n        msg note: rip:uint64 {\n        }\n    }\n    msg main: args:array -> int32 {\n    }\n}\n", lex::bobLanguage()),
              "class Device 2-5\nmsg Device note: 3-4\nmsg main: 6-7\n");
    EXPECT_EQ(names(L"import a\n\nclass Shape(Base):\n    @property\n    def area(self, x: int = 1) -> int:\n        return 1\n\n    async def go(self):\n        pass\n\ndef main():\n    pass\n", lex::pythonLanguage()),
              "class Shape(Base) 2-8\ndef Shape.area(self, x: int = 1) 4-5\ndef Shape.go(self) 7-8\ndef main() 10-11\n");
    const auto all = codetools::declarationsIn(L"struct A {\n  void f() {\n  }\n};\n", &lex::cppLanguage());
    ASSERT_NE(codetools::declarationAt(all, 1), nullptr);
    EXPECT_EQ(codetools::declarationAt(all, 1)->name, L"A::f()");
    EXPECT_EQ(codetools::declarationAt(all, 9), nullptr);
}

// Braces that go from one line to several, or back.
TEST(DiffBraces, OneLineToSeveral) {
    const std::wstring one = L"void f() {\n    if (a) { return 1; }\n    done();\n}\n";
    const std::wstring several = L"void f() {\n    if (a) {\n        return 1;\n    }\n    done();\n}\n";
    EXPECT_EQ(sides(both(one, several)), 
              " void f() { |  void f() {\n"
              "-    if (a) { return 1; } | +    if (a) {\n"
              ". | +        return 1;\n"
              ". | +    }\n"
              "     done(); |      done();\n"
              " } |  }\n");
    EXPECT_EQ(sides(both(several, one)), 
              " void f() { |  void f() {\n"
              "-    if (a) { | +    if (a) { return 1; }\n"
              "-        return 1; | .\n"
              "-    } | .\n"
              "     done(); |      done();\n"
              " } |  }\n");
}

TEST(DiffBraces, TwoStatements) {
    const std::wstring one = L"void f() {\n    if (a) { x = 1; go(x); }\n}\n";
    const std::wstring several = L"void f() {\n    if (a) {\n        x = 1;\n        go(x);\n    }\n}\n";
    EXPECT_EQ(sides(both(one, several)), 
              " void f() { |  void f() {\n"
              "-    if (a) { x = 1; go(x); } | +    if (a) {\n"
              ". | +        x = 1;\n"
              ". | +        go(x);\n"
              ". | +    }\n"
              " } |  }\n");
    EXPECT_EQ(sides(both(several, one)), 
              " void f() { |  void f() {\n"
              "-    if (a) { | +    if (a) { x = 1; go(x); }\n"
              "-        x = 1; | .\n"
              "-        go(x); | .\n"
              "-    } | .\n"
              " } |  }\n");
}

TEST(DiffBraces, BracesAdded) {
    const std::wstring one = L"void f() {\n    if (a)\n        return 1;\n    done();\n}\n";
    const std::wstring several = L"void f() {\n    if (a) {\n        return 1;\n    }\n    done();\n}\n";
    EXPECT_EQ(sides(both(one, several)), 
              " void f() { |  void f() {\n"
              "-    if (a) | +    if (a)[ {]\n"
              "         return 1; |          return 1;\n"
              ". | +    }\n"
              "     done(); |      done();\n"
              " } |  }\n");
    EXPECT_EQ(sides(both(several, one)), 
              " void f() { |  void f() {\n"
              "-    if (a)[ {] | +    if (a)\n"
              "         return 1; |          return 1;\n"
              "-    } | .\n"
              "     done(); |      done();\n"
              " } |  }\n");
}

TEST(DiffBraces, BraceOwnLine) {
    const std::wstring one = L"void f() {\n    if (a) {\n        return 1;\n    }\n}\n";
    const std::wstring several = L"void f()\n{\n    if (a)\n    {\n        return 1;\n    }\n}\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-void f() { | +void f()\n"
              ". | +{\n"
              "-    if (a) { | +    if (a)\n"
              ". | +    {\n"
              "         return 1; |          return 1;\n"
              "     } |      }\n"
              " } |  }\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-void f() | +void f() {\n"
              "-{ | .\n"
              "-    if (a) | +    if (a) {\n"
              "-    { | .\n"
              "         return 1; |          return 1;\n"
              "     } |      }\n"
              " } |  }\n");
}

TEST(DiffBraces, Else) {
    const std::wstring one = L"    if (a) { one(); } else { two(); }\n    done();\n";
    const std::wstring several = L"    if (a) {\n        one();\n    } else {\n        two();\n    }\n    done();\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-    if (a) { one(); } else { two(); } | +    if (a) {\n"
              ". | +        one();\n"
              ". | +    } else {\n"
              ". | +        two();\n"
              ". | +    }\n"
              "     done(); |      done();\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    if (a) { | +    if (a) { one(); } else { two(); }\n"
              "-        one(); | .\n"
              "-    } else { | .\n"
              "-        two(); | .\n"
              "-    } | .\n"
              "     done(); |      done();\n");
}

TEST(DiffBraces, Mixed) {
    const std::wstring one = L"struct S {\n    int one() { return 1; }\n    int two() { return 2; }\n    int three() { return 3; }\n    int four() {\n        return 4;\n    }\n};\n";
    const std::wstring several = L"struct S {\n    int one() { return 10; }\n    int two() {\n        log(\"two\");\n        return 2;\n    }\n    int three() { return 3; }\n    int four() { return 4; }\n};\n";
    EXPECT_EQ(sides(both(one, several)), 
              " struct S { |  struct S {\n"
              "-    int one() { return [1]; } | +    int one() { return [10]; }\n"
              "-    int two() { return 2; } | +    int two() {\n"
              ". | +        [log(\"two\");]\n"
              ". | +        return 2;\n"
              ". | +    }\n"
              "     int three() { return 3; } |      int three() { return 3; }\n"
              "-    int four() { | +    int four() { return 4; }\n"
              "-        return 4; | .\n"
              "-    } | .\n"
              " }; |  };\n");
    EXPECT_EQ(sides(both(several, one)), 
              " struct S { |  struct S {\n"
              "-    int one() { return [10]; } | +    int one() { return [1]; }\n"
              "-    int two() { | +    int two() { return 2; }\n"
              "-        [log(\"two\");] | .\n"
              "-        return 2; | .\n"
              "-    } | .\n"
              "     int three() { return 3; } |      int three() { return 3; }\n"
              "-    int four() { return 4; } | +    int four() {\n"
              ". | +        return 4;\n"
              ". | +    }\n"
              " }; |  };\n");
}

TEST(DiffBraces, List) {
    const std::wstring one = L"int all[] = { 1, 2, 3 };\nint x;\n";
    const std::wstring several = L"int all[] = {\n    1,\n    2,\n    3,\n};\nint x;\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-int all[] = { 1, 2, 3 }; | +int all[] = {\n"
              ". | +    1,\n"
              ". | +    2,\n"
              ". | +    3[,]\n"
              ". | +};\n"
              " int x; |  int x;\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-int all[] = { | +int all[] = { 1, 2, 3 };\n"
              "-    1, | .\n"
              "-    2, | .\n"
              "-    3[,] | .\n"
              "-}; | .\n"
              " int x; |  int x;\n");
}

TEST(DiffBraces, Lambda) {
    const std::wstring one = L"    run([](int a) { return a + 1; });\n    next();\n";
    const std::wstring several = L"    run([](int a) {\n        return a + 2;\n    });\n    next();\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-    run([](int a) { return a + [1]; }); | +    run([](int a) {\n"
              ". | +        return a + [2];\n"
              ". | +    });\n"
              "     next(); |      next();\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    run([](int a) { | +    run([](int a) { return a + [1]; });\n"
              "-        return a + [2]; | .\n"
              "-    }); | .\n"
              "     next(); |      next();\n");
}

TEST(DiffBraces, Wrapped) {
    const std::wstring one = L"    one();\n    if (a) { two(); }\n    three();\n";
    const std::wstring several = L"    if (ready) {\n        one();\n        if (a) { two(); }\n        three();\n    }\n";
    EXPECT_EQ(sides(both(one, several)), 
              ". | +    if (ready) {\n"
              "~    one(); | ~        one();\n"
              "~    if (a) { two(); } | ~        if (a) { two(); }\n"
              "~    three(); | ~        three();\n"
              ". | +    }\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    if (ready) { | .\n"
              "~        one(); | ~    one();\n"
              "~        if (a) { two(); } | ~    if (a) { two(); }\n"
              "~        three(); | ~    three();\n"
              "-    } | .\n");
}

TEST(DiffBraces, Repeated) {
    const std::wstring one = L"    if (a) { return 1; }\n    if (b) { return 2; }\n    if (c) { return 3; }\n";
    const std::wstring several = L"    if (a) {\n        return 1;\n    }\n    if (b) {\n        return 2;\n    }\n    if (c) {\n        return 3;\n    }\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-    if (a) { return 1; } | +    if (a) {\n"
              ". | +        return 1;\n"
              ". | +    }\n"
              "-    if (b) { return 2; } | +    if (b) {\n"
              ". | +        return 2;\n"
              ". | +    }\n"
              "-    if (c) { return 3; } | +    if (c) {\n"
              ". | +        return 3;\n"
              ". | +    }\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    if (a) { | +    if (a) { return 1; }\n"
              "-        return 1; | .\n"
              "-    } | .\n"
              "-    if (b) { | +    if (b) { return 2; }\n"
              "-        return 2; | .\n"
              "-    } | .\n"
              "-    if (c) { | +    if (c) { return 3; }\n"
              "-        return 3; | .\n"
              "-    } | .\n");
}

TEST(DiffBraces, SwitchCases) {
    const std::wstring one = L"    switch (k) {\n        case 1: { go(); break; }\n        case 2: { stop(); break; }\n        default: return;\n    }\n";
    const std::wstring several = L"    switch (k) {\n        case 1: {\n            go(fast);\n            break;\n        }\n        case 2: { stop(); break; }\n        default: {\n            return;\n        }\n    }\n";
    EXPECT_EQ(sides(both(one, several)), 
              "     switch (k) { |      switch (k) {\n"
              "-        case 1: { go(); break; } | +        case 1: {\n"
              ". | +            go([fast]);\n"
              ". | +            break;\n"
              ". | +        }\n"
              "         case 2: { stop(); break; } |          case 2: { stop(); break; }\n"
              "-        default: return; | +        default: [{]\n"
              ". | +            return;\n"
              ". | +        }\n"
              "     } |      }\n");
    EXPECT_EQ(sides(both(several, one)), 
              "     switch (k) { |      switch (k) {\n"
              "-        case 1: { | +        case 1: { go(); break; }\n"
              "-            go([fast]); | .\n"
              "-            break; | .\n"
              "-        } | .\n"
              "         case 2: { stop(); break; } |          case 2: { stop(); break; }\n"
              "-        default: [{] | +        default: return;\n"
              "-            return; | .\n"
              "-        } | .\n"
              "     } |      }\n");
}

TEST(DiffBraces, NestedAndEdited) {
    const std::wstring one = L"    for (auto& x : all) { if (x.ok) { use(x); } }\n    end();\n";
    const std::wstring several = L"    for (auto& x : all) {\n        if (x.ok) {\n            use(x, true);\n        }\n    }\n    end();\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-    for (auto& x : all) { if (x.ok) { use(x); } } | +    for (auto& x : all) {\n"
              ". | +        if (x.ok) {\n"
              ". | +            use(x[, true]);\n"
              ". | +        }\n"
              ". | +    }\n"
              "     end(); |      end();\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    for (auto& x : all) { | +    for (auto& x : all) { if (x.ok) { use(x); } }\n"
              "-        if (x.ok) { | .\n"
              "-            use(x[, true]); | .\n"
              "-        } | .\n"
              "-    } | .\n"
              "     end(); |      end();\n");
}

TEST(DiffBraces, Unrelated) {
    const std::wstring one = L"    if (a) { return 1; }\n";
    const std::wstring several = L"    while (next()) {\n        send(data, size);\n        count += size;\n    }\n";
    EXPECT_EQ(sides(both(one, several)), 
              "-    if (a) { return 1; } | .\n"
              ". | +    while (next()) {\n"
              ". | +        send(data, size);\n"
              ". | +        count += size;\n"
              ". | +    }\n");
    EXPECT_EQ(sides(both(several, one)), 
              "-    while (next()) { | .\n"
              "-        send(data, size); | .\n"
              "-        count += size; | .\n"
              "-    } | .\n"
              ". | +    if (a) { return 1; }\n");
}

TEST(DiffBraces, OnlyLineBreaksIsSaidOnce) {
    const std::wstring one = L"void f() {\n    if (a) { return 1; }\n    run([](int a) { return a + 1; });\n}\n";
    const std::wstring several = L"void f() {\n    if (a) {\n        return 1;\n    }\n    run([](int a) {\n        return a + 2;\n    });\n}\n";
    const DiffTexts texts = both(one, several);
    EXPECT_EQ(texts.unified.changes.size(), 1u);
    EXPECT_EQ(badges(texts.after), "0:line 2;2:line breaks only;");
    EXPECT_EQ(badges(texts.before), "");
    EXPECT_EQ(texts.before.rows.size(), texts.after.rows.size());
    // In a string a line end is text.
    EXPECT_EQ(badges(both(L"auto s = R\"(one two)\";\n", L"auto s = R\"(one\ntwo)\";\n").after).find("line breaks"), std::string::npos);
}

TEST(DiffText, SideBySideHasARowForEachOfTheOthers) {
    const DiffTexts texts = both(L"void f() {\n    one();\n    gone(1, 2);\n    two();\n}\n", L"void f() {\n    if (x) {\n        one();\n        two();\n    }\n}\n");
    ASSERT_EQ(texts.before.rows.size(), texts.after.rows.size());
    EXPECT_EQ(shown(texts.before), "@function  f()\n void f() {\n.\n~    one();\n-    gone(1, 2);\n~    two();\n.\n }\n");
    EXPECT_EQ(shown(texts.after), "@\n void f() {\n+    if (x) {\n~        one();\n.\n~        two();\n+    }\n }\n");
    EXPECT_EQ(texts.before.rows[3].oldNumber, 2u);
    EXPECT_EQ(texts.before.rows[3].newNumber, 0u);
    EXPECT_EQ(texts.after.rows[3].newNumber, 3u);
    EXPECT_EQ(texts.before.codeIn(0, texts.before.text.size()), L"void f() {\n    one();\n    gone(1, 2);\n    two();\n}\n") << "no headings nor fillers in a copy";
    for (std::size_t i = 0; i < texts.before.rows.size(); ++i) {
        EXPECT_EQ(texts.before.rows[i].change, texts.after.rows[i].change);
    }
}
