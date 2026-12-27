// The quick pick's matching (ide/FuzzyMatcher).

#include <FuzzyMatcher.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

using codetools::FuzzyMatcher;

namespace {

bool fits(const std::string& typed, const std::string& text) {
    FuzzyMatcher::Match match;
    return FuzzyMatcher(typed).match(text, match);
}

int score(const std::string& typed, const std::string& text, std::size_t nameAt = 0) {
    FuzzyMatcher::Match match;
    return FuzzyMatcher(typed).match(text, nameAt, match) ? match.score : -1000;
}

// The text with the letters matched in brackets.
std::string marked(const std::string& typed, const std::string& text, std::size_t nameAt = 0) {
    FuzzyMatcher::Match match;
    if (!FuzzyMatcher(typed).match(text, nameAt, match)) {
        return std::string();
    }
    std::string out;
    std::size_t at = 0;
    for (const auto& mark : match.marks) {
        out += text.substr(at, mark.first - at) + "[" + text.substr(mark.first, mark.second) + "]";
        at = mark.first + mark.second;
    }
    return out + text.substr(at);
}

std::vector<std::string> ranked(const std::string& typed, std::vector<std::string> names) {
    std::stable_sort(names.begin(), names.end(), [&](const std::string& a, const std::string& b) { return score(typed, a) > score(typed, b); });
    return names;
}

}  // namespace

TEST(FuzzyMatcher, LettersMustBeInOrder) {
    EXPECT_TRUE(fits("cmpUnit", "CompletionUnit"));
    EXPECT_TRUE(fits("cu", "CompletionUnit"));
    EXPECT_FALSE(fits("uc", "CompletionUnit"));
    EXPECT_FALSE(fits("cmpUnits", "CompletionUnit"));
    EXPECT_FALSE(fits("aa", "are"));   // one a, used once
    EXPECT_TRUE(fits("", "anything"));
    EXPECT_FALSE(fits("a", ""));
}

TEST(FuzzyMatcher, CaseDoesNotMatterButTheSameCaseWins) {
    EXPECT_TRUE(fits("SHAPE", "shape"));
    EXPECT_GT(score("Shape", "Shape"), score("shape", "Shape"));
    EXPECT_EQ(ranked("Area", { "area", "Area" }).front(), "Area");
}

TEST(FuzzyMatcher, BlanksDoNotCount) {
    EXPECT_EQ(score("cmp unit", "CompletionUnit"), score("cmpunit", "CompletionUnit"));
    EXPECT_TRUE(FuzzyMatcher("  ").empty());
}

TEST(FuzzyMatcher, MarksTheHumpsAndWordStarts) {
    EXPECT_EQ(marked("cu", "CompletionUnit"), "[C]ompletion[U]nit");
    EXPECT_EQ(marked("cmpUnit", "CompletionUnit"), "[C]o[mp]letion[Unit]");
    EXPECT_EQ(marked("fs", "find_symbols"), "[f]ind_[s]ymbols");
    EXPECT_EQ(marked("hp", "readHTTPPage"), "read[H]TTP[P]age");
}

TEST(FuzzyMatcher, PrefersWordStartsRunsAndShortNames) {
    EXPECT_EQ(ranked("sym", { "assymetry", "findSymbols" }).front(), "findSymbols");
    EXPECT_EQ(ranked("area", { "aXrXeXa", "areaOf" }).front(), "areaOf");
    EXPECT_EQ(ranked("open", { "openDocumentAtTheLineGiven", "openAt", "open" }), (std::vector<std::string>{ "open", "openAt", "openDocumentAtTheLineGiven" }));
}

TEST(FuzzyMatcher, TheNameBeatsItsContainer) {
    // "area" in the name, or only in the class it is in.
    EXPECT_GT(score("area", "Shape::area", 7), score("area", "AreaMap::size", 9));
    EXPECT_EQ(marked("shar", "Shape::area", 7), "[Sh]ape::[ar]ea");
    EXPECT_EQ(marked("a", "Area::area", 6), "Area::[a]rea");
}

TEST(FuzzyMatcher, ALongTextIsLookedAtFromItsEnd) {
    const std::string text = std::string(2000, 'x') + "/File.cpp";
    EXPECT_TRUE(fits("file", text));
    EXPECT_EQ(marked("file", text).find("[File]"), 2001u);
}
