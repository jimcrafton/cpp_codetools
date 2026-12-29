// The completion list's text rules (CompletionController.h): where the word being completed starts, which items fit what
// is typed, and each kind's icon. The list's keys and look are covered by the GUI tests.

#include "../extension/NativeEditControls/CallSite.h"
#include "../extension/NativeEditControls/CompletionController.h"

#include <newui/utils.h>
#include <gtest/gtest.h>

#include <newui/piecetree.h>

using namespace CodeToolsVsix;

namespace {

std::vector<std::string> namesOf(const std::vector<CompletionItem>& items, const std::vector<std::size_t>& indices) {
    std::vector<std::string> out;
    for (std::size_t index : indices) {
        out.push_back(items[index].name);
    }
    return out;
}

}

TEST(CompletionListTest, TheWordStartsAfterTheLastCharacterThatCantBeInAName) {
    EXPECT_EQ(CompletionController::wordStart(L"item.co", 7), 5u);
    EXPECT_EQ(CompletionController::wordStart(L"item.", 5), 5u);
    EXPECT_EQ(CompletionController::wordStart(L"std::vec", 8), 5u);   // not the ::
    EXPECT_EQ(CompletionController::wordStart(L"sq ar", 5), 3u);
    EXPECT_EQ(CompletionController::wordStart(L"abc", 0), 0u);
    EXPECT_EQ(CompletionController::wordStart(L"abc", 99), 0u);
}

TEST(CompletionListTest, ItemsStartingWithWhatIsTypedComeFirstThoseOnlyContainingItLater) {
    const std::vector<CompletionItem> items = {
        {"copy", "message", ""}, {"cost", "message", ""}, {"costWithTax:", "message", ""}, {"Count", "class", ""}, {"area", "message", ""}};
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"")), (std::vector<std::string>{"copy", "cost", "costWithTax:", "Count", "area"}));
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"co")), (std::vector<std::string>{"copy", "cost", "costWithTax:", "Count"}));
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"COS")), (std::vector<std::string>{"cost", "costWithTax:"}));
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"tax")), (std::vector<std::string>{"costWithTax:"}));
    EXPECT_TRUE(CompletionController::matching(items, L"zz").empty());
}

TEST(CompletionListTest, NameCharactersIncludeABobSelectorsColon) {
    EXPECT_TRUE(CompletionController::isWordChar(L'a'));
    EXPECT_TRUE(CompletionController::isWordChar(L'_'));
    EXPECT_TRUE(CompletionController::isWordChar(L'7'));
    EXPECT_TRUE(CompletionController::isWordChar(L':'));
    EXPECT_FALSE(CompletionController::isWordChar(L' '));
    EXPECT_FALSE(CompletionController::isWordChar(L'.'));
    EXPECT_FALSE(CompletionController::isWordChar(L'('));
}

TEST(CompletionListTest, EachLanguagesKindsHaveASymbolIcon) {
    EXPECT_NE(CompletionList::iconFor("method").find("symbols/method.svg"), std::string::npos);
    EXPECT_NE(CompletionList::iconFor("message").find("symbols/method.svg"), std::string::npos);
    EXPECT_NE(CompletionList::iconFor("field").find("symbols/field.svg"), std::string::npos);
    EXPECT_NE(CompletionList::iconFor("local").find("symbols/variable.svg"), std::string::npos);
    EXPECT_NE(CompletionList::iconFor("record").find("symbols/struct.svg"), std::string::npos);
    EXPECT_NE(CompletionList::iconFor("constructor").find("symbols/ctor.svg"), std::string::npos);
    EXPECT_TRUE(CompletionList::iconFor("keyword").empty());
}

TEST(CompletionListTest, ItemsWithTheSameNameAreOneRowSayingHowManyMore) {
    const std::vector<CompletionItem> merged = CompletionController::mergedByName({
        {"Item", "class", "Item"}, {"item", "variable", "Item item"}, {"Item", "constructor", "Item()"},
        {"Item", "constructor", "Item(const Item &)"}, {"add", "method", "void add(int)"}, {"add", "method", "void add(double)"}});
    ASSERT_EQ(merged.size(), 3u);
    EXPECT_EQ(merged[0].name, "Item");
    EXPECT_EQ(merged[0].kind, "class");
    EXPECT_EQ(merged[0].detail, "Item  (+2 overloads)");
    EXPECT_EQ(merged[1].detail, "Item item");
    EXPECT_EQ(merged[2].detail, "void add(int)  (+1 overload)");
}

TEST(CompletionListTest, EachNameFitsByHowCloseItIsToWhatIsTyped) {
    EXPECT_EQ(CompletionController::fit("item", ""), 1);
    EXPECT_EQ(CompletionController::fit("item", "item"), 1);
    EXPECT_EQ(CompletionController::fit("Item", "item"), 2);
    EXPECT_EQ(CompletionController::fit("items", "it"), 3);
    EXPECT_EQ(CompletionController::fit("Items", "it"), 4);
    EXPECT_EQ(CompletionController::fit("costWithTax:", "cwt"), 5);
    EXPECT_EQ(CompletionController::fit("costWithTax:", "coWiTa"), 5);
    EXPECT_EQ(CompletionController::fit("get_file_name", "gfn"), 5);
    EXPECT_EQ(CompletionController::fit("costWithTax:", "with"), 5);   // a word start, then the letters after it
    EXPECT_EQ(CompletionController::fit("subtotal", "tot"), 6);
    EXPECT_EQ(CompletionController::fit("cost", "cst"), 7);
    EXPECT_EQ(CompletionController::fit("cost", "zz"), 0);
}

TEST(CompletionListTest, TheBestFitComesFirstThenTheShorterThenTheLanguagesOrder) {
    const std::vector<CompletionItem> items = {
        {"iterator", "class", ""}, {"Item", "class", ""}, {"item", "variable", ""}, {"isItem", "function", ""},
        {"items", "field", ""}, {"limit", "variable", ""}};
    // "it": the prefix in this case (shortest first), then in another case, then word starts, then contained.
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"it")),
              (std::vector<std::string>{"item", "items", "iterator", "Item", "isItem", "limit"}));
    // Typed out: the same name first, then the same in another case, then longer ones.
    EXPECT_EQ(namesOf(items, CompletionController::matching(items, L"item")),
              (std::vector<std::string>{"item", "Item", "items", "isItem"}));
    // Equal fits keep the language's order (here: its first two, both prefixes of the same length).
    const std::vector<CompletionItem> same = {{"cost", "message", ""}, {"copy", "message", ""}};
    EXPECT_EQ(namesOf(same, CompletionController::matching(same, L"co")), (std::vector<std::string>{"cost", "copy"}));
}

// ---- signature help ----------------------------------------------------------------------------

namespace {

// `text` with the caret at its |: "<call's name>:<argument as typed so far>", or "none".
std::string callAt(std::wstring text) {
    const std::size_t caret = text.find(L'|');
    text.erase(caret, 1);
    const CallSite call = enclosingCall(text, caret);
    if (!call.found) {
        return "none";
    }
    const std::wstring name = text.substr(0, call.open);
    const std::wstring argument = text.substr(call.argument, caret - call.argument);
    return std::string(name.begin(), name.end()) + ":" + std::string(argument.begin(), argument.end());
}

}

TEST(CallSiteTest, FindsTheInnermostCallAndTheArgumentAtTheCaret) {
    EXPECT_EQ(callAt(L"f(|)"), "f:");
    EXPECT_EQ(callAt(L"f(1, 2|)"), "f: 2");
    EXPECT_EQ(callAt(L"f(g(1, 2), |"), "f: ");
    EXPECT_EQ(callAt(L"f(g(1,|"), "f(g:");
    EXPECT_EQ(callAt(L"make<int>(|"), "make<int>:");
    EXPECT_EQ(callAt(L"f(a[1, 2], b|"), "f: b");
}

TEST(CallSiteTest, IsNotInACallOutsideOneOrInAStatementsParentheses) {
    EXPECT_EQ(callAt(L"f(1)|"), "none");
    EXPECT_EQ(callAt(L"if (|"), "none");
    EXPECT_EQ(callAt(L"x = (|"), "none");
    EXPECT_EQ(callAt(L"f([]() { |"), "none");
    EXPECT_EQ(callAt(L"// f(|"), "none");
}

TEST(CallSiteTest, ASnapshotAnswersLikeAString) {
    std::wstring text;
    for (int i = 0; i < 260; ++i) {   // longer than it looks back, with a call open for longer than that too
        text += i == 20 ? L"first(\n" : i % 7 == 0 ? L"  call(a, g(1, 2),\n" : i % 7 == 3 ? L"  b); }\n" : L"  x.y = \"(\"; z_1\n";
    }
    const newui::text::PieceTree tree(std::u16string(text.begin(), text.end()));
    std::size_t calls = 0;
    for (std::size_t caret = 0; caret <= text.size() + 2; caret += 3) {
        const CallSite expected = enclosingCall(text, caret);
        const CallSite call = enclosingCall(tree, caret);
        ASSERT_EQ(call.found, expected.found) << caret;
        ASSERT_EQ(call.open, expected.open) << caret;
        ASSERT_EQ(call.argument, expected.argument) << caret;
        ASSERT_EQ(CompletionController::wordStart(tree, caret), CompletionController::wordStart(text, caret)) << caret;
        calls += call.found ? 1 : 0;
    }
    EXPECT_GT(calls, 100u);
}

TEST(CallSiteTest, BracketsAndCommasInStringsAndCommentsDontCount) {
    EXPECT_EQ(callAt(L"f(\")\", /* ) , */ x|"), "f: /* ) , */ x");
    EXPECT_EQ(callAt(L"f(\"a, (|"), "f:\"a, (");
}

TEST(SignatureTipTest, BreaksAfterParametersWithTheCurrentOneApart) {
    const std::string text = "int area(int width, int height)";
    const SignatureItem item{ text, text.find("int height"), 10 };
    std::string joined;
    std::vector<std::string> current;
    const std::vector<SignatureTip::Piece> pieces = SignatureTip::pieces(item);
    for (const SignatureTip::Piece& piece : pieces) {
        joined += piece.text;
        if (piece.current) {
            current.push_back(piece.text);
        }
    }
    EXPECT_EQ(joined, text);
    EXPECT_EQ(current, (std::vector<std::string>{ "int height" }));
    ASSERT_EQ(pieces.size(), 3u);
    EXPECT_EQ(pieces[0].text, "int area(int width, ");
    EXPECT_EQ(SignatureTip::pieces({ "void f()", 0, 0 }).size(), 1u);
}

TEST(SignatureTipTest, CyclesThroughTheOverloadsAroundTheEnds) {
    SignatureTip tip;
    tip.setItems({ { "a" }, { "b" }, { "c" } }, 0);
    tip.cycle(-1);
    EXPECT_EQ(tip.selected(), 2u);
    tip.cycle(1);
    EXPECT_EQ(tip.selected(), 0u);
}

TEST(LinkTextTest, IsTheWholeNameOrAnIncludesFileName) {
    const std::u16string all = u"#include <a/b.h>  // x\nfoo.bar_1(12, \"s\");\n# include \"c.h\"";
    const newui::text::PieceTree text(all);
    const auto at = [&](const std::u16string& where, bool includes = true) {
        const LinkText link = linkTextAt(text, all.find(where), includes);
        return newui::utf16ToUtf8(all.substr(link.start, link.length));
    };
    EXPECT_EQ(at(u"/b.h"), "<a/b.h>");
    EXPECT_EQ(at(u"/b.h", false), "");
    EXPECT_EQ(at(u"b.h>", false), "b") << "not C++: just a name";
    EXPECT_EQ(at(u"include <"), "");
    EXPECT_EQ(at(u"oo.bar"), "foo");
    EXPECT_EQ(at(u"ar_1"), "bar_1");
    EXPECT_EQ(at(u"12,"), "") << "a number";
    EXPECT_EQ(at(u"("), "");
    EXPECT_EQ(at(u"c.h"), "\"c.h\"");
    EXPECT_EQ(linkTextAt(text, all.size(), true).length, 0u);
}
