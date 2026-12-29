// collectProblems / problemOnLine / nextProblem / previousProblem / problemSummary: the lines with a
// squiggle that the C++ editor's "1 of N problems" steps through - plain data, no UI.

#include <gtest/gtest.h>

#include "../extension/NativeEditControls/ProblemList.h"
#include "../extension/NativeEditControls/HighlightController.h"

using namespace CodeToolsVsix;

namespace {

newui::text::TextStyleRange range(std::size_t start, std::size_t length, const char* style, const std::string& message = "") {
    newui::text::TextStyleRange r;
    r.start = start;
    r.length = length;
    r.style = style;
    r.annotation = message;
    return r;
}

const newui::text::PieceTree kText(u"int a;\nint b = ;\nint c;\nint d = e;\n");   // lines 0..3 start at 0, 7, 17, 24

std::vector<Problem> linesWithProblems(std::initializer_list<std::size_t> lines) {
    std::vector<Problem> problems;
    for (std::size_t line : lines) {
        Problem p;
        p.line = line;
        problems.push_back(p);
    }
    return problems;
}

}

TEST(ProblemList, OneProblemPerLineInLineOrderWithItsPositionAndMessage) {
    const auto problems = collectProblems({
        range(32, 1, kProblemStyleName, "undeclared 'e'"),     // line 3, the 'e'
        range(15, 1, kProblemStyleName, "expected expression") // line 1, the ';'
    }, kText);

    ASSERT_EQ(problems.size(), 2u);
    EXPECT_EQ(problems[0].line, 1u);
    EXPECT_EQ(problems[0].start, 15u);
    EXPECT_EQ(problems[0].column, 8u);   // 15 - 7
    EXPECT_EQ(problems[0].message, "expected expression");
    EXPECT_TRUE(problems[0].isError);
    EXPECT_EQ(problems[1].line, 3u);
    EXPECT_EQ(problems[1].column, 8u);   // 32 - 24
}

TEST(ProblemList, SeveralRangesOnALineAreOneProblem) {
    const auto problems = collectProblems({ range(7, 3, kProblemStyleName), range(15, 1, kProblemStyleName, "later") }, kText);

    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].start, 7u) << "the first one on the line";
    EXPECT_EQ(problems[0].message, "later") << "but a message found on the line is kept";
}

TEST(ProblemList, OtherStylesAreNotProblems) {
    const auto problems = collectProblems({ range(0, 3, "keyword"), range(4, 1, "match"), range(15, 1, kWarningStyleName) }, kText);

    ASSERT_EQ(problems.size(), 1u);
    EXPECT_FALSE(problems[0].isError) << "a warning";
}

TEST(ProblemList, AnErrorOutranksAWarningOnTheSameLine) {
    const auto problems = collectProblems({
        range(7, 3, kWarningStyleName, "a warning"), range(15, 1, kProblemStyleName, "an error") }, kText);

    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(problems[0].isError);
    EXPECT_EQ(problems[0].message, "an error");
    EXPECT_EQ(problems[0].start, 15u);
}

TEST(ProblemList, CrLfAndLoneCrEndLinesToo) {
    const newui::text::PieceTree text(u"one\r\ntwo\rthree\nfour");   // lines start at 0, 5, 9, 15
    const auto problems = collectProblems({ range(6, 1, kProblemStyleName), range(10, 1, kProblemStyleName),
                                            range(16, 1, kProblemStyleName) }, text);

    ASSERT_EQ(problems.size(), 3u);
    EXPECT_EQ(problems[0].line, 1u);
    EXPECT_EQ(problems[1].line, 2u);
    EXPECT_EQ(problems[2].line, 3u);
    EXPECT_EQ(problems[2].column, 1u);
}

TEST(ProblemList, ARangePastTheEndOfTheTextIsClampedToItsLastLine) {
    const auto problems = collectProblems({ range(9999, 1, kProblemStyleName) }, newui::text::PieceTree(u"a\nb"));
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].line, 1u);
}

TEST(ProblemList, NoRangesNoProblems) {
    EXPECT_TRUE(collectProblems({}, kText).empty());
}

TEST(ProblemList, TheCaretIsOnAProblemOnlyOnItsLine) {
    const auto problems = linesWithProblems({ 1, 3, 8 });

    EXPECT_EQ(problemOnLine(problems, 3), std::optional<std::size_t>(1));
    EXPECT_EQ(problemOnLine(problems, 8), std::optional<std::size_t>(2));
    EXPECT_FALSE(problemOnLine(problems, 0).has_value());
    EXPECT_FALSE(problemOnLine(problems, 2).has_value());
    EXPECT_FALSE(problemOnLine(problems, 99).has_value());
}

TEST(ProblemList, NextIsTheFirstLaterLineAndWrapsToTheFirst) {
    const auto problems = linesWithProblems({ 1, 3, 8 });

    EXPECT_EQ(nextProblem(problems, 0), std::optional<std::size_t>(0));
    EXPECT_EQ(nextProblem(problems, 1), std::optional<std::size_t>(1)) << "from a problem's own line: the one after it";
    EXPECT_EQ(nextProblem(problems, 2), std::optional<std::size_t>(1));
    EXPECT_EQ(nextProblem(problems, 8), std::optional<std::size_t>(0)) << "past the last: wraps";
    EXPECT_EQ(nextProblem(problems, 50), std::optional<std::size_t>(0));
}

TEST(ProblemList, PreviousIsTheLastEarlierLineAndWrapsToTheLast) {
    const auto problems = linesWithProblems({ 1, 3, 8 });

    EXPECT_EQ(previousProblem(problems, 9), std::optional<std::size_t>(2));
    EXPECT_EQ(previousProblem(problems, 8), std::optional<std::size_t>(1)) << "from a problem's own line: the one before it";
    EXPECT_EQ(previousProblem(problems, 4), std::optional<std::size_t>(1));
    EXPECT_EQ(previousProblem(problems, 1), std::optional<std::size_t>(2)) << "before the first: wraps";
    EXPECT_EQ(previousProblem(problems, 0), std::optional<std::size_t>(2));
}

TEST(ProblemList, WithNoProblemsThereIsNowhereToGo) {
    EXPECT_FALSE(nextProblem({}, 3).has_value());
    EXPECT_FALSE(previousProblem({}, 3).has_value());
    EXPECT_FALSE(problemOnLine({}, 3).has_value());
}

TEST(ProblemList, WithOneProblemNextAndPreviousStayOnIt) {
    const auto problems = linesWithProblems({ 4 });
    EXPECT_EQ(nextProblem(problems, 4), std::optional<std::size_t>(0));
    EXPECT_EQ(previousProblem(problems, 4), std::optional<std::size_t>(0));
}

TEST(ProblemList, TheSummaryCountsAndSaysWhichOneTheCaretIsOn) {
    EXPECT_EQ(problemSummary(0, std::nullopt), "");
    EXPECT_EQ(problemSummary(1, std::nullopt), "1 problem");
    EXPECT_EQ(problemSummary(3, std::nullopt), "3 problems");
    EXPECT_EQ(problemSummary(3, std::optional<std::size_t>(1)), "2 of 3 problems");
    EXPECT_EQ(problemSummary(1, std::optional<std::size_t>(0)), "1 of 1 problems");
}

// ---- build problems ----

TEST(BuildProblems, MarkTheWordAtTheColumnOrTheLineWithoutItsIndentation) {
    const std::u16string text = u"int a;\r\n    return missing;\r\n\r\nend";
    const auto ranges = buildProblemRanges({ { 2, 12, true, "undeclared" }, { 2, 0, false, "whole line" }, { 4, 99, true, "past it" }, { 9, 1, true, "no such line" } }, newui::text::PieceTree(text));
    ASSERT_EQ(ranges.size(), 3u);
    EXPECT_TRUE(text.substr(ranges[0].start, ranges[0].length) == u"missing");
    EXPECT_EQ(ranges[0].style, kProblemStyleName);
    EXPECT_EQ(ranges[0].annotation, "undeclared");
    EXPECT_TRUE(text.substr(ranges[1].start, ranges[1].length) == u"return missing;");
    EXPECT_EQ(ranges[1].style, kWarningStyleName);
    EXPECT_TRUE(text.substr(ranges[2].start, ranges[2].length) == u"end") << "a column past the line marks the line";
}

TEST(BuildProblems, MessagesAtAnOffsetAreErrorsFirstAndOnce) {
    const std::vector<newui::text::TextStyleRange> own{ { 4, 3, kWarningStyleName, "careful" }, { 4, 3, kProblemStyleName, "wrong" } };
    const std::vector<newui::text::TextStyleRange> build{ { 0, 10, kProblemStyleName, "Build error C1: wrong" }, { 4, 1, kProblemStyleName, "wrong" }, { 4, 1, "keyword", "no" } };
    EXPECT_EQ(problemMessagesAt({ &own, &build }, 4), "wrong\nBuild error C1: wrong\ncareful");
    EXPECT_EQ(problemMessagesAt({ &own, &build }, 8), "Build error C1: wrong");
    EXPECT_EQ(problemMessagesAt({ &own, &build }, 10), "");
}

// ---- problems while typing ----

namespace {

const newui::text::PieceTree kTyped(u"one;\nConsole\nreturn;\n");   // lines 0..2 start at 0, 5, 13
constexpr std::size_t kCaret = 12;                            // after "Console"

std::vector<std::string> stylesOf(const std::vector<newui::text::TextStyleRange>& ranges) {
    std::vector<std::string> out;
    for (const newui::text::TextStyleRange& r : ranges) {
        out.push_back(r.style);
    }
    return out;
}

using Styles = std::vector<std::string>;

}

TEST(ProblemsWhileTyping, ANewOneOnTheTypedLineWaitsForThePauseAndIsThenQuiet) {
    const auto found = { range(5, 7, kProblemStyleName, "expected ';'") };
    EXPECT_TRUE(problemsWhileTyping(found, {}, kTyped, kCaret, TypingPhase::Typing).empty());
    EXPECT_TRUE(problemsWhileTyping(found, {}, kTyped, kCaret, TypingPhase::Settled).empty());
    const auto paused = problemsWhileTyping(found, {}, kTyped, kCaret, TypingPhase::Paused);
    EXPECT_EQ(stylesOf(paused), Styles{ kQuietProblemStyleName });
    EXPECT_EQ(paused.front().annotation, "expected ';'") << "for the tooltip and the list";
    EXPECT_EQ(stylesOf(problemsWhileTyping(found, paused, kTyped, kCaret, TypingPhase::Typing)), Styles{ kQuietProblemStyleName })
        << "typing on keeps it as it was";
    EXPECT_EQ(stylesOf(problemsWhileTyping(found, paused, kTyped, kCaret, TypingPhase::Idle)), Styles{ kProblemStyleName });
    EXPECT_EQ(stylesOf(problemsWhileTyping(found, {}, kTyped, 13, TypingPhase::Settled)), Styles{ kProblemStyleName }) << "another line";
}

TEST(ProblemsWhileTyping, OthersWaitOnlyWhileTheTypedLineHasOneWaiting) {
    const auto elsewhere = range(13, 6, kProblemStyleName, "unexpected return");
    EXPECT_TRUE(problemsWhileTyping({ elsewhere }, {}, kTyped, kCaret, TypingPhase::Typing).empty());
    EXPECT_EQ(problemsWhileTyping({ elsewhere }, {}, kTyped, kCaret, TypingPhase::Settled).size(), 1u);
    const std::vector<newui::text::TextStyleRange> both{ range(5, 7, kProblemStyleName, "expected ';'"), elsewhere };
    EXPECT_TRUE(problemsWhileTyping(both, {}, kTyped, kCaret, TypingPhase::Settled).empty());
    EXPECT_EQ(stylesOf(problemsWhileTyping(both, {}, kTyped, kCaret, TypingPhase::Paused)), (Styles{ kQuietProblemStyleName, kProblemStyleName }));
}

TEST(ProblemsWhileTyping, WhatWasShownStaysWhatIsFixedGoesAndOtherStylesPass) {
    const auto old = range(5, 7, kProblemStyleName, "undeclared");
    const auto faded = range(0, 4, "inactive");
    EXPECT_EQ(stylesOf(problemsWhileTyping({ faded, old }, { old }, kTyped, kCaret, TypingPhase::Typing)), (Styles{ "inactive", kProblemStyleName }));
    EXPECT_TRUE(problemsWhileTyping({}, { old }, kTyped, kCaret, TypingPhase::Typing).empty());
    EXPECT_TRUE(problemsWhileTyping({ range(5, 7, kProblemStyleName, "another") }, { old }, kTyped, kCaret, TypingPhase::Typing).empty());
}

TEST(ProblemsWhileTyping, QuietOnesCountAndHaveTheirMessages) {
    const std::vector<newui::text::TextStyleRange> quiet{ range(5, 7, kQuietProblemStyleName, "expected ';'") };
    const auto problems = collectProblems(quiet, kTyped);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(problems[0].isError);
    EXPECT_EQ(problems[0].message, "expected ';'");
    EXPECT_EQ(problemMessagesAt({ &quiet }, 6), "expected ';'");
}
