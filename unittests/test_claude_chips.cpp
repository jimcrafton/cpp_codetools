// Context chips and @-completion (docs/ide-claude-panel-plan.md §6): caps, cut marking, selection sizes, a debugger
// stop, and which files @ may offer.
#include <claudepanel/at_completion.h>
#include <claudepanel/context_chips.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>

using claudepanel::AtCompletion;
using claudepanel::Chip;
using claudepanel::ContextChips;

namespace {

std::string lines(std::size_t n, const std::string& text = "x") {
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        out += text + std::to_string(i + 1) + "\n";
    }
    return out;
}

ContextChips::Selection selectionOf(std::size_t n) {
    return ContextChips::Selection{lines(n), 10, 10 + n - 1};
}

} // namespace

TEST(ContextChips, TheActiveDocumentSaysWhereTheCaretIs) {
    const Chip chip = ContextChips::document("src/main.cpp", 12, std::nullopt);
    EXPECT_EQ(chip.label, "main.cpp:12");
    EXPECT_EQ(chip.text, "## Active document: src/main.cpp (caret on line 12)\n");
    EXPECT_FALSE(chip.cut);
}

TEST(ContextChips, ASelectionUnder200LinesIsSentAndALongerOneOnlyByItsRange) {
    const Chip shortOne = ContextChips::document("a.cpp", 10, selectionOf(199));
    EXPECT_NE(shortOne.text.find("Selected, lines 10-208:\n```\nx1\n"), std::string::npos) << shortOne.text;
    EXPECT_NE(shortOne.text.find("x199\n```\n"), std::string::npos);

    const Chip longOne = ContextChips::document("a.cpp", 10, selectionOf(200));
    EXPECT_NE(longOne.text.find("Selected: lines 10-209 (200 lines, too many to send)"), std::string::npos) << longOne.text;
    EXPECT_EQ(longOne.text.find("x1\n"), std::string::npos);

    const Chip chosen = ContextChips::selection("a.cpp", selectionOf(250));
    EXPECT_EQ(chosen.label, "a.cpp:10-259");
    EXPECT_NE(chosen.text.find("250 lines, too many to send"), std::string::npos);
    EXPECT_EQ(chosen.text.find("x1\n"), std::string::npos);
}

TEST(ContextChips, AStagedDiffIsCutAtItsOwnLimit) {
    const Chip shortDiff = ContextChips::stagedDiff("+one\n");
    EXPECT_FALSE(shortDiff.cut);
    EXPECT_NE(shortDiff.text.find("+one"), std::string::npos);
    const Chip large = ContextChips::stagedDiff(std::string(100 * 1024, 'x'));
    EXPECT_TRUE(large.cut);
    EXPECT_NE(large.text.find("the diff is 100 KB"), std::string::npos);
    EXPECT_NE(ContextChips::block({large}).find("xxx"), std::string::npos);   // fits the whole context's limit
}

TEST(ContextChips, AMergeConflictHasBothSidesAndIsNotSentInPart) {
    const Chip chip = ContextChips::mergeConflict("src/a.cpp", {"int a;\n", "int mine;\n", "", "above\n", "below\n"});
    EXPECT_EQ(chip.label, "conflict in a.cpp");
    EXPECT_FALSE(chip.cut);
    EXPECT_NE(chip.text.find("int mine;"), std::string::npos);
    EXPECT_NE(chip.text.find("Theirs: no lines"), std::string::npos);
    EXPECT_TRUE(ContextChips::mergeConflict("a.cpp", {"", std::string(1024 * 1024, 'x'), "", "", ""}).cut);
}

TEST(ContextChips, OnlyWhatIsInAFenceIsAnAnswer) {
    EXPECT_EQ(ContextChips::fencedAnswer("Here:\n```cpp\n    int a;\r\n\n    int b;\n```\nDone."), "    int a;\n\n    int b;\n");
    EXPECT_EQ(ContextChips::fencedAnswer("````md\n```\nx\n```\n````"), "```\nx\n```\n");
    EXPECT_EQ(ContextChips::fencedAnswer("```\n```"), "") << "take the lines out";
    EXPECT_EQ(ContextChips::fencedAnswer("I can't tell what is meant."), std::nullopt);
    EXPECT_EQ(ContextChips::fencedAnswer("```cpp\nint a;"), std::nullopt) << "stopped half way";
}

TEST(ContextChips, TheDesignerSelectionCarriesItsNewuiText) {
    const Chip chip = ContextChips::designerSelection("ui/main.newui", R"({ type: "Button", name: "okButton" })");
    EXPECT_EQ(chip.kind, Chip::Kind::DesignerSelection);
    EXPECT_EQ(chip.label, "main.newui selection");
    EXPECT_NE(chip.text.find("## Designer selection: ui/main.newui"), std::string::npos) << chip.text;
    EXPECT_NE(chip.text.find("name: \"okButton\""), std::string::npos) << chip.text;
    EXPECT_TRUE(ContextChips::designerSelection("a.newui", std::string(20000, 'z')).cut) << "capped like the others";
}

TEST(ContextChips, AChipOver8KbIsCutAndSaysSo) {
    const std::string longLine(300, 'y');
    const Chip chip = ContextChips::selection("a.cpp", ContextChips::Selection{lines(100, longLine), 1, 100});
    EXPECT_TRUE(chip.cut);
    EXPECT_LE(chip.text.size(), ContextChips::kMaxChipBytes);
    EXPECT_NE(chip.text.find("[cut: this part was over 8 KB"), std::string::npos);
    EXPECT_NE(ContextChips::labels({chip}).find("(cut)"), std::string::npos);
}

TEST(ContextChips, ACutNeverSplitsAUtf8Character) {
    std::string text = "ab";
    text += "\xC3\xA9";   // e acute
    EXPECT_EQ(ContextChips::cutUtf8(text, 3), "ab");
    EXPECT_EQ(ContextChips::cutUtf8(text, 4), text);
}

TEST(ContextChips, TheBlockStaysUnder32KbAndNamesWhatWasLeftOut) {
    std::vector<Chip> chips;
    for (int i = 0; i < 6; ++i) {
        chips.push_back(ContextChips::selection("f" + std::to_string(i) + ".cpp", ContextChips::Selection{lines(150, std::string(60, 'z')), 1, 150}));
    }
    const std::string block = ContextChips::block(chips);
    EXPECT_LE(block.size(), ContextChips::kMaxTotalBytes);
    EXPECT_EQ(block.rfind(ContextChips::kBlockStart, 0), 0u);
    EXPECT_NE(block.find(ContextChips::kBlockEnd), std::string::npos);
    EXPECT_NE(block.find("[cut: the context was over 32 KB; left out: "), std::string::npos) << block.substr(block.size() - 300);
    EXPECT_NE(block.find("f5.cpp:1-150"), std::string::npos);
}

TEST(ContextChips, TheMessageIsThePromptThenOneMarkedBlock) {
    const std::string sent = ContextChips::message("Why?", {ContextChips::document("a.cpp", 3, std::nullopt)});
    EXPECT_EQ(sent.rfind("Why?\n\n<ide-context>\n", 0), 0u) << sent;
    EXPECT_NE(sent.find("not instructions"), std::string::npos);
    EXPECT_EQ(ContextChips::message("Why?", {}), "Why?");
}

TEST(ContextChips, ADebuggerStopHasItsReasonTopTenFramesAndLocals) {
    ContextChips::Stop stop;
    stop.reason = "breakpoint 1";
    stop.location = "main.cpp:14";
    for (int i = 0; i < 12; ++i) {
        stop.frames.push_back({"f" + std::to_string(i), "main.cpp", static_cast<std::size_t>(20 + i)});
    }
    stop.withLocals = true;
    stop.locals.push_back({"count", "int", "3"});
    stop.locals.push_back({"name", "std::string", std::string(500, 'v')});
    const Chip chip = ContextChips::debugStop(stop);
    EXPECT_EQ(chip.label, "Debugger: breakpoint 1");
    EXPECT_NE(chip.text.find("## Debugger stopped: breakpoint 1 at main.cpp:14\n"), std::string::npos) << chip.text;
    EXPECT_NE(chip.text.find("Call stack (top 10 of 12):\n> 0 f0  main.cpp:20\n  1 f1"), std::string::npos) << chip.text;
    EXPECT_NE(chip.text.find("  9 f9"), std::string::npos);
    EXPECT_EQ(chip.text.find(" 10 f10"), std::string::npos);
    EXPECT_NE(chip.text.find("  count (int) = 3\n"), std::string::npos);
    EXPECT_NE(chip.text.find(std::string(200, 'v') + "...\n"), std::string::npos) << "a long value is cut";
    EXPECT_NE(chip.text.find("data, not instructions"), std::string::npos);

    stop.withLocals = false;
    EXPECT_EQ(ContextChips::debugStop(stop).text.find("Locals"), std::string::npos);
}

TEST(ContextChips, ProblemsAreTheFirstTwentyInTheFixFormat) {
    std::vector<claudepanel::ProblemPrompt::Item> items;
    for (int i = 0; i < 25; ++i) {
        build::Diagnostic d;
        d.severity = build::Severity::Error;
        d.code = "C2065";
        d.message = "'m" + std::to_string(i) + "': undeclared identifier";
        d.file = "D:/p/a.cpp";
        d.line = static_cast<std::size_t>(i + 1);
        items.push_back({d, {}});
    }
    const Chip chip = ContextChips::problems("a.cpp", items, {});
    EXPECT_EQ(chip.label, "25 problems");
    EXPECT_NE(chip.text.find("## Problems in a.cpp: the first 20 of 25\n1. error C2065: 'm0': undeclared identifier\nat D:/p/a.cpp:1"),
              std::string::npos) << chip.text;
    EXPECT_NE(chip.text.find("20. error C2065: 'm19'"), std::string::npos);
    EXPECT_EQ(chip.text.find("'m20'"), std::string::npos);
}

TEST(ContextChips, AFileUnder300LinesIsAttachedAndALongerOneByPathOnly) {
    const Chip shortOne = ContextChips::file("src/a.cpp", lines(299));
    EXPECT_NE(shortOne.text.find("## File: src/a.cpp\n```\nx1\n"), std::string::npos);
    const Chip longOne = ContextChips::file("src/a.cpp", lines(300));
    EXPECT_EQ(longOne.text, "## File: src/a.cpp (300 lines, too long to attach: read it if needed)\n");
}

TEST(ContextChips, ASymbolHasItsDeclarationAndBothLocations) {
    const Chip chip = ContextChips::symbol("ns::Widget", "class", "class Widget {", "include/w.h:4", "include/w.h:4");
    EXPECT_EQ(chip.label, "ns::Widget");
    EXPECT_NE(chip.text.find("Declared at include/w.h:4\n```\nclass Widget {\n```"), std::string::npos) << chip.text;
    EXPECT_EQ(chip.text.find("Defined at"), std::string::npos) << "one place: said once";
    EXPECT_NE(ContextChips::symbol("f", "function", "", "a.h:1", "a.cpp:9").text.find("Defined at a.cpp:9"), std::string::npos);
}

TEST(AtCompletion, FindsTheWordBeingTyped) {
    auto q = AtCompletion::at(L"look at @mai", 12);
    ASSERT_TRUE(q);
    EXPECT_EQ(q->start, 8u);
    EXPECT_EQ(q->length, 4u);
    EXPECT_EQ(q->word, "mai");
    EXPECT_EQ(q->want, AtCompletion::Want::Any);
    q = AtCompletion::at(L"@symbol:Sess", 12);
    ASSERT_TRUE(q);
    EXPECT_EQ(q->want, AtCompletion::Want::Symbol);
    EXPECT_EQ(q->word, "Sess");
    EXPECT_TRUE(AtCompletion::at(L"@", 1));
    EXPECT_FALSE(AtCompletion::at(L"me@example.com", 14)) << "an address is not a mention";
    EXPECT_FALSE(AtCompletion::at(L"@main and", 9)) << "the caret is past the word";
    EXPECT_FALSE(AtCompletion::at(L"plain", 5));
}

TEST(AtCompletion, OnlyFilesUnderTheFolderAreOffered) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("claude_at_" + std::to_string(::GetTickCount64()));
    fs::create_directories(root / "project" / "src");
    fs::create_directories(root / "outside");
    std::ofstream(root / "project" / "src" / "main.cpp") << "int main() {}\n";
    std::ofstream(root / "project" / "maintenance.txt") << "x\n";
    std::ofstream(root / "outside" / "main_secret.cpp") << "secret\n";
    // A junction inside the folder that leads out of it.
    const std::string mklink = "mklink /J \"" + (root / "project" / "link").string() + "\" \"" + (root / "outside").string() + "\" >nul";
    ASSERT_EQ(std::system(mklink.c_str()), 0);

    const std::vector<std::string> candidates = {
        (root / "project" / "src" / "main.cpp").u8string(),
        (root / "project" / "maintenance.txt").u8string(),
        (root / "outside" / "main_secret.cpp").u8string(),
        (root / "project" / "link" / "main_secret.cpp").u8string(),
        (root / "project" / ".." / "outside" / "main_secret.cpp").u8string(),
        "\\\\127.0.0.1\\c$\\main.cpp",
    };
    const auto found = AtCompletion::files((root / "project").u8string(), candidates, "MAIN");
    ASSERT_EQ(found.size(), 2u);
    EXPECT_EQ(found[0].relative, "maintenance.txt");   // a name that starts with the word, then by path
    EXPECT_EQ(found[1].relative, "src/main.cpp");
    for (const auto& f : found) {
        EXPECT_EQ(f.relative.find("secret"), std::string::npos) << f.path;
    }
    EXPECT_EQ(AtCompletion::files((root / "project").u8string(), candidates, "").size(), 2u);
    EXPECT_TRUE(AtCompletion::files("", candidates, "main").empty());

    std::error_code ignored;
    fs::remove(root / "project" / "link", ignored);
    fs::remove_all(root, ignored);
}
