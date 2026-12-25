// CompletionSession: a translation unit of its own for completion, and signature help (Session::signaturesAt too).

#include "cpptools/completionsession.h"

#include <algorithm>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

namespace {

using cpptools::Completion;
using cpptools::CompletionSession;
using cpptools::Signature;

const std::string kCode =
    "struct Item {\n"
    "    int price = 0;\n"
    "    int cost() const { return price * 2; }\n"
    "};\n"
    "int area(int width, int height);\n"
    "double area(double radius);\n"
    "void draw(int x, int y = 0, const char* label = nullptr);\n"
    "int total(const Item& item, Item* other, int count) {\n"
    "    int sum = 0;\n"
    "    return sum;\n"
    "}\n";

// kCode with `typed` put in before "return sum"; `offset`: just after it.
std::string withTyped(const std::string& typed, std::size_t& offset) {
    std::string text = kCode;
    const std::size_t at = text.find("return sum");
    text.insert(at, typed);
    offset = at + typed.size();
    return text;
}

bool lists(const std::vector<Completion>& found, const std::string& name) {
    return std::any_of(found.begin(), found.end(), [&](const Completion& c) { return c.name == name; });
}

std::string current(const Signature& signature) {
    return signature.text.substr(signature.parameterStart, signature.parameterLength);
}

const Signature* find(const std::vector<Signature>& signatures, const std::string& text) {
    const auto at = std::find_if(signatures.begin(), signatures.end(), [&](const Signature& s) { return s.text == text; });
    return at != signatures.end() ? &*at : nullptr;
}

std::vector<std::tuple<std::string, std::string, std::string>> sorted(const std::vector<Completion>& found) {
    std::vector<std::tuple<std::string, std::string, std::string>> out;
    for (const Completion& c : found) {
        out.emplace_back(c.name, c.kind, c.detail);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

TEST(CompletionSessionTest, ListsMembersAfterADotAndAnArrowInTextNewerThanTheParse) {
    CompletionSession session;
    std::size_t at = 0;
    EXPECT_TRUE(session.completeAt(kCode, 0).empty()) << "nothing parsed";
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    for (const char* typed : { "item.", "other->" }) {
        const std::string text = withTyped(typed, at);
        const std::vector<Completion> found = session.completeAt(text, at);
        EXPECT_TRUE(lists(found, "price")) << typed;
        EXPECT_TRUE(lists(found, "cost")) << typed;
        EXPECT_FALSE(lists(found, "total")) << typed;
    }
    EXPECT_EQ(session.reparseCount(), 0u);
}

TEST(CompletionSessionTest, FindsALocalTypedSinceTheLastRefreshWithNoReparse) {
    CompletionSession session;
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    std::size_t at = 0;
    const std::string text = withTyped("Item freshLocal;\n    ", at);
    EXPECT_TRUE(lists(session.completeAt(text, at), "freshLocal"));
    const std::string member = withTyped("Item freshLocal;\n    freshLocal.", at);
    EXPECT_TRUE(lists(session.completeAt(member, at), "price"));
    EXPECT_EQ(session.parseCount(), 1u);
    EXPECT_EQ(session.reparseCount(), 0u);
}

TEST(CompletionSessionTest, GivesTheSameItemsAsTheDocumentsSession) {
    cpptools::Session session;
    session.update("unit.cpp", kCode);
    CompletionSession unit;
    ASSERT_TRUE(unit.refresh("unit.cpp", kCode));
    for (const char* typed : { "", "item.", "Item::" }) {
        std::size_t at = 0;
        const std::string text = withTyped(typed, at);
        const auto expected = sorted(session.completeAt(text, at));
        EXPECT_FALSE(expected.empty()) << typed;
        EXPECT_EQ(sorted(unit.completeAt(text, at)), expected) << typed;
    }
}

TEST(CompletionSessionTest, RefreshReparsesChangedTextAndStartsOverForOtherFlags) {
    CompletionSession session;
    const std::string code = "#ifdef EXTRA\nint extraName;\n#endif\nint plainName;\nint x = ";
    std::vector<std::string> args = cpptools::defaultCompileArgs();
    ASSERT_TRUE(session.refresh("unit.cpp", code, args));
    EXPECT_TRUE(session.isFor("unit.cpp", args));
    EXPECT_FALSE(lists(session.completeAt(code, code.size()), "extraName"));

    ASSERT_TRUE(session.refresh("unit.cpp", code, args));
    EXPECT_EQ(session.reparseCount(), 0u) << "the same text: nothing to do";
    ASSERT_TRUE(session.refresh("unit.cpp", "int earlier;\n" + code, args));
    EXPECT_EQ(session.reparseCount(), 1u);

    args.push_back("-DEXTRA");
    EXPECT_FALSE(session.isFor("unit.cpp", args));
    ASSERT_TRUE(session.refresh("unit.cpp", code, args));
    EXPECT_EQ(session.parseCount(), 2u);
    EXPECT_TRUE(lists(session.completeAt(code, code.size()), "extraName"));
}

TEST(CompletionSessionTest, CanBeDroppedAndParsedAgain) {
    CompletionSession session;
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    session.drop();
    EXPECT_FALSE(session.isFor("unit.cpp", cpptools::defaultCompileArgs()));
    std::size_t at = 0;
    const std::string text = withTyped("item.", at);
    EXPECT_TRUE(session.completeAt(text, at).empty());
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    EXPECT_TRUE(lists(session.completeAt(text, at), "price"));
}

TEST(CompletionSessionTest, TwoUnitsOnTwoFilesWorkAtTheSameTime) {
    const auto complete = [](const std::string& name, bool& ok) {
        const std::string code = "struct S { int " + name + "; };\nvoid f(S s) {\n    s.\n}\n";
        CompletionSession session;
        ok = session.refresh(name + ".cpp", code);
        for (int i = 0; i < 10 && ok; ++i) {
            const std::vector<Completion> found = session.completeAt(code, code.find("s.\n") + 2);
            ok = lists(found, name) && !lists(found, name == "first" ? "second" : "first");
        }
    };
    bool first = false;
    bool second = false;
    std::thread other([&]() { complete("second", second); });
    complete("first", first);
    other.join();
    EXPECT_TRUE(first);
    EXPECT_TRUE(second);
}

TEST(CompletionSessionTest, SignaturesFollowTheArgumentAndCountTheOverloads) {
    CompletionSession session;
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    std::size_t at = 0;
    std::string text = withTyped("area(", at);
    std::vector<Signature> found = session.signaturesAt(text, at);
    ASSERT_EQ(found.size(), 2u);
    const Signature* two = find(found, "int area(int width, int height)");
    const Signature* one = find(found, "double area(double radius)");
    ASSERT_NE(two, nullptr) << found[0].text << " / " << found[1].text;
    ASSERT_NE(one, nullptr);
    EXPECT_EQ(current(*two), "int width");
    EXPECT_EQ(current(*one), "double radius");

    text = withTyped("area(1,", at);
    found = session.signaturesAt(text, at);
    ASSERT_EQ(found.size(), 1u) << "only one takes a second argument";
    EXPECT_EQ(current(found[0]), "int height");

    // The document's session says the same.
    cpptools::Session document;
    document.update("unit.cpp", kCode);
    ASSERT_EQ(document.signaturesAt(text, at).size(), 1u);
    EXPECT_EQ(document.signaturesAt(text, at)[0].text, found[0].text);

    text = withTyped("sum = ", at);
    EXPECT_TRUE(session.signaturesAt(text, at).empty()) << "not in a call";
}

TEST(CompletionSessionTest, SignaturesShowParametersWithDefaults) {
    CompletionSession session;
    ASSERT_TRUE(session.refresh("unit.cpp", kCode));
    std::size_t at = 0;
    const std::string text = withTyped("draw(1, 2, ", at);
    const std::vector<Signature> found = session.signaturesAt(text, at);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].text.rfind("void draw(int x, int y", 0), 0u) << found[0].text;
    EXPECT_NE(current(found[0]).find("label"), std::string::npos) << found[0].text;
}
