// ProblemPrompt: what "Fix with Claude" sends for a build problem.

#include <claudepanel/problem_prompt.h>

#include <gtest/gtest.h>

using build::Diagnostic;
using build::Severity;
using claudepanel::ProblemPrompt;

namespace {

Diagnostic make(Severity severity, const std::string& message, std::uint32_t line = 0, const char* file = "C:\\p\\a.cpp") {
    Diagnostic d;
    d.severity = severity;
    d.message = message;
    d.file = file;
    d.line = line;
    return d;
}

ProblemPrompt::Source text(const std::string& content) {
    return [content](const std::filesystem::path&) { return std::optional<std::string>(content); };
}

std::string numbered(int count) {
    std::string all;
    for (int i = 1; i <= count; ++i) {
        all += "L" + std::to_string(i) + "\n";
    }
    return all;
}

bool has(const std::string& all, const std::string& part) {
    return all.find(part) != std::string::npos;
}

} // namespace

TEST(ClaudeProblemPrompt, NotesGoWithTheProblemBeforeThemAndItemsMatchTheProblemsRows) {
    const auto items = ProblemPrompt::items({make(Severity::Note, "stray"), make(Severity::Error, "e1"), make(Severity::Note, "n1"),
                                             make(Severity::Note, "n2"), make(Severity::Warning, "w1")});
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].problem.message, "e1");
    ASSERT_EQ(items[0].notes.size(), 2u);
    EXPECT_EQ(items[0].notes[1].message, "n2");
    EXPECT_EQ(items[1].problem.message, "w1");
    EXPECT_TRUE(items[1].notes.empty());
}

TEST(ClaudeProblemPrompt, OneProblemHasItsLocationNotesAndMarkedLines) {
    ProblemPrompt::Item item{make(Severity::Error, "'x': undeclared identifier", 2), {make(Severity::Note, "see here", 1)}};
    item.problem.code = "C2065";
    item.problem.column = 8;
    const std::string prompt = ProblemPrompt::fixOne(item, text("int f() {\r\nreturn x;\r\n}\r\n"));
    EXPECT_EQ(prompt.rfind("Fix this build error.\n\n"
                           "error C2065: 'x': undeclared identifier\n"
                           "at C:\\p\\a.cpp:2:8\n"
                           "  note: see here (C:\\p\\a.cpp:1)\n"
                           "```\n"
                           "  1 | int f() {\n"
                           "> 2 | return x;\n"
                           "  3 | }\n"
                           "```\n\n", 0), 0u) << prompt;
}

TEST(ClaudeProblemPrompt, TheExcerptIsCutToTheLinesAround) {
    const std::string prompt = ProblemPrompt::fixOne({make(Severity::Error, "e", 20), {}}, text(numbered(100)));
    EXPECT_FALSE(has(prompt, "L11\n"));
    EXPECT_TRUE(has(prompt, "  12 | L12\n"));
    EXPECT_TRUE(has(prompt, "> 20 | L20\n"));
    EXPECT_TRUE(has(prompt, "  28 | L28\n"));
    EXPECT_FALSE(has(prompt, "L29\n"));
    // Numbers line up, at the end of the file too.
    const std::string end = ProblemPrompt::fixOne({make(Severity::Error, "e", 100), {}}, text(numbered(100)));
    EXPECT_TRUE(has(end, "   99 | L99\n> 100 | L100\n```")) << end;
}

TEST(ClaudeProblemPrompt, WithoutReadableLinesOnlyTheProblemIsSent) {
    const ProblemPrompt::Source none = [](const std::filesystem::path&) { return std::optional<std::string>(); };
    EXPECT_FALSE(has(ProblemPrompt::fixOne({make(Severity::Error, "e", 3), {}}, none), "```"));
    EXPECT_FALSE(has(ProblemPrompt::fixOne({make(Severity::Error, "e", 9), {}}, text("one line\n")), "```")) << "edited since";
    EXPECT_FALSE(has(ProblemPrompt::fixOne({make(Severity::Error, "e", 0), {}}, text("a\n")), "```"));
    // A linker error names no source file.
    const std::string link = ProblemPrompt::fixOne({make(Severity::Error, "unresolved external", 0, ""), {}}, text("a\n"));
    EXPECT_TRUE(has(link, "error: unresolved external\n\n")) << link;
    EXPECT_FALSE(has(link, "\nat ")) << link;
}

TEST(ClaudeProblemPrompt, SourceTextCannotEndItsBlockAndLongLinesAreCutBetweenCharacters) {
    EXPECT_TRUE(has(ProblemPrompt::fixOne({make(Severity::Error, "e", 1), {}}, text("// ```` end\n")), "`````\n> 1 | // ```` end\n`````\n"));
    // 299 bytes, then a two-byte character across the limit: dropped whole.
    const std::string longLine = std::string(299, 'a') + "\xC3\xA9" + "tail\n";
    const std::string prompt = ProblemPrompt::fixOne({make(Severity::Error, "e", 1), {}}, text(longLine));
    EXPECT_TRUE(has(prompt, std::string(299, 'a') + "...\n")) << prompt;
}

TEST(ClaudeProblemPrompt, FixErrorsSendsErrorsOnlyAndSaysHowManyAreLeftOut) {
    EXPECT_EQ(ProblemPrompt::fixErrors({}, text("")), "");
    EXPECT_EQ(ProblemPrompt::fixErrors({{make(Severity::Warning, "w", 1), {}}}, text("a\n")), "");
    std::vector<ProblemPrompt::Item> items{{make(Severity::Warning, "warned", 1), {}}, {make(Severity::Error, "bad1", 1), {}}};
    EXPECT_EQ(ProblemPrompt::fixErrors(items, text("a\n")), ProblemPrompt::fixOne(items[1], text("a\n")));
    for (int i = 2; i <= 12; ++i) {
        items.push_back({make(Severity::Error, "bad" + std::to_string(i), 1), {}});
    }
    const std::string prompt = ProblemPrompt::fixErrors(items, text("a\n"));
    EXPECT_TRUE(has(prompt, "the first 10 of 12")) << prompt;
    EXPECT_TRUE(has(prompt, "10. error: bad10\n"));
    EXPECT_FALSE(has(prompt, "bad11"));
    EXPECT_FALSE(has(prompt, "warned"));
}
