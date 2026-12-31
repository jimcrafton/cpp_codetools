// Tests for the C++ side of the editors: cppFoldsFor() / analyzeCpp(), the shared HighlightController
// working on a TextFoldingControl, and CppEditor hosting it all in a ScrollView.

#include "test_args.h"
#include "../3rdparty/newui/unittests/testowner.h"
#include "../extension/NativeEditControls/CppDiagnostics.h"
#include "../extension/NativeEditControls/CppEditor.h"
#include "../extension/NativeEditControls/CppHighlight.h"
#include "../extension/NativeEditControls/HighlightController.h"
#include "../extension/NativeEditControls/TextEncoding.h"

#include <newui/bundle.h>
#include <newui/clipboardmgr.h>
#include <newui/text.h>
#include <newui/utils.h>
#include <newui/fontmanager.h>
#include <newui/rootview.h>
#include <newui/texthistory.h>
#include <newui/uicolormanager.h>

#include <lex/highlight.h>

#include <dwrite.h>

#include <cpptools/compileflags.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using CodeToolsVsix::analyzeCpp;
using CodeToolsVsix::cppFoldsFor;
using CodeToolsVsix::HighlightController;
using CodeToolsVsix::HighlightResult;
using newui::text::TextFold;

namespace
{
    // What each fold hides, in start order.
    std::vector<std::wstring> hidden(const std::wstring& text, std::vector<TextFold> folds)
    {
        std::sort(folds.begin(), folds.end(), [](const TextFold& a, const TextFold& b) { return a.start < b.start; });
        std::vector<std::wstring> out;
        for (const TextFold& fold : folds) {
            out.push_back(text.substr(fold.start, fold.length));
        }
        return out;
    }

    std::vector<std::wstring> hidden(const std::wstring& text)
    {
        return hidden(text, cppFoldsFor(text));
    }

    newui::Color themeColor(lex::StyleId style)
    {
        const lex::Theme theme = newui::UIColorManager::isDarkMode() ? lex::Theme::dark() : lex::Theme::light();
        const std::uint32_t argb = theme.style(style).foreground;
        return newui::Color(((argb >> 16) & 0xFF) / 255.0f, ((argb >> 8) & 0xFF) / 255.0f,
            (argb & 0xFF) / 255.0f, ((argb >> 24) & 0xFF) / 255.0f);
    }

    const newui::text::TextColorRun* runAt(const std::vector<newui::text::TextColorRun>& runs, std::size_t at)
    {
        for (const newui::text::TextColorRun& run : runs) {
            if (at >= run.start && at < run.start + run.length) {
                return &run;
            }
        }
        return nullptr;
    }
}

// ---- folds -------------------------------------------------------------------------------------

TEST(CppFolds, BracesSpanningLinesFoldWhatIsBetweenThem)
{
    const std::wstring text = L"int main() {\n  if (x) {\n    y();\n  }\n}\n";
    const std::vector<TextFold> folds = cppFoldsFor(text);
    ASSERT_EQ(folds.size(), 2u);
    EXPECT_EQ(hidden(text, folds), (std::vector<std::wstring>{ L"\n  if (x) {\n    y();\n  }\n", L"\n    y();\n  " }));
    for (const TextFold& fold : folds) {
        EXPECT_EQ(fold.placeholder, u"...");
        EXPECT_FALSE(fold.collapsed);
    }
}

TEST(CppFolds, BracesOnOneLineDoNotFold)
{
    EXPECT_TRUE(cppFoldsFor(L"int a[] = {1, 2};\nstruct S { int x; };\nauto f = [] { return 1; };\n").empty());
    EXPECT_TRUE(cppFoldsFor(L"").empty());
}

TEST(CppFolds, MultiLineBlockCommentsFold)
{
    EXPECT_EQ(hidden(L"/* one\n two */\nint x;"), (std::vector<std::wstring>{ L" one\n two " }));
    EXPECT_TRUE(cppFoldsFor(L"/* one line */ int x;").empty());
    EXPECT_EQ(hidden(L"/* open\n never closed"), (std::vector<std::wstring>{ L" open\n never closed" })) << "an unterminated one hides to the end";
}

TEST(CppFolds, PreprocessorGroupsFoldBetweenTheirDirectives)
{
    const std::wstring text = L"#if A\nint a;\n#else\nint b;\n#endif\n";
    const std::vector<TextFold> folds = cppFoldsFor(text);
    EXPECT_EQ(hidden(text, folds), (std::vector<std::wstring>{ L"\nint a;\n", L"\nint b;\n" }));
    for (const TextFold& fold : folds) {
        EXPECT_EQ(fold.placeholder, u" ... ");
    }

    EXPECT_EQ(hidden(L"#if A\na\n#elif B\nb\n#else\nc\n#endif\n").size(), 3u);
    EXPECT_EQ(hidden(L"#if A\n#if B\nx\n#endif\n#endif\n").size(), 2u) << "nested groups";
    EXPECT_EQ(hidden(L"#ifdef X\n#endif\n"), (std::vector<std::wstring>{ L"\n" })) << "an empty group still folds its line break";
    EXPECT_EQ(hidden(L"  #  ifndef X\nint x;\n  # endif\n"), (std::vector<std::wstring>{ L"\nint x;\n  " })) << "indented and spaced directives";
}

TEST(CppFolds, UnmatchedAndHiddenBracesAndDirectivesAreIgnored)
{
    EXPECT_TRUE(cppFoldsFor(L"} {\n").empty());
    EXPECT_TRUE(cppFoldsFor(L"{\n\n").empty()) << "an unclosed brace has nothing to fold";
    EXPECT_TRUE(cppFoldsFor(L"#endif\n#else\n").empty());
    // Braces inside a raw string or a comment aren't braces.
    EXPECT_TRUE(cppFoldsFor(L"const char* s = R\"(\n{\n)\";\n// {\n").empty());
    EXPECT_TRUE(cppFoldsFor(L"\"{\" \"}\"\n'{' '}'\n").empty());
}

TEST(CppFolds, ATextThatIsMostlyGarbageStillYieldsSaneFolds)
{
    // Whatever the lexer makes of it, every fold must lie inside the text.
    const std::wstring text = L"{\n\"open\n{ /*\n}\n#if\n'\n}\nR\"x(\n{\n";
    for (const TextFold& fold : cppFoldsFor(text)) {
        EXPECT_LE(fold.start + fold.length, text.size());
        EXPECT_GT(fold.length, 0u);
    }
}

// ---- the analyzer ------------------------------------------------------------------------------

TEST(CppAnalyze, ColorsSquigglesAndFoldsInOnePass)
{
    const std::wstring text = L"int a = 08;\nvoid f() {\n  return;\n}\n";
    const HighlightResult result = analyzeCpp(text);

    bool keyword = false, problem = false;
    for (const newui::text::TextStyleRange& range : result.ranges) {
        if (range.style == "keyword" && range.start == 0 && range.length == 3) keyword = true;
        if (range.style == CodeToolsVsix::kProblemStyleName && range.start == 8) problem = true;   // the malformed "08"
    }
    EXPECT_TRUE(keyword);
    EXPECT_TRUE(problem);
    EXPECT_TRUE(result.foldsValid);
    ASSERT_EQ(result.folds.size(), 1u);
    EXPECT_EQ(text.substr(result.folds[0].start, result.folds[0].length), L"\n  return;\n");
}

// ---- HighlightController on a TextFoldingControl ------------------------------------------------

TEST(HighlightController, ColorsAndFoldsAppearAndCollapsedFoldsSurviveAnEdit)
{
    newui::TextFoldingControl control;
    control.setModel(new newui::text::HistoryTextModel());
    HighlightController highlight(control, &analyzeCpp);
    int passes = 0;
    highlight.setOnApplied([&passes](HighlightResult&) { ++passes; });

    const std::wstring text = L"void a() {\n  x();\n}\nvoid b() {\n  y();\n}\n";
    control.setText(newui::fromWide(text));   // no run loop: analyzed and applied on the spot
    EXPECT_EQ(passes, 1);
    ASSERT_EQ(control.folds().size(), 2u);
    ASSERT_NE(runAt(control.colorRuns(), 0), nullptr);
    EXPECT_EQ(runAt(control.colorRuns(), 0)->color, themeColor(lex::StyleId::Keyword));   // void

    // Collapse the second one; an edit above it re-analyzes, and it is still collapsed.
    std::vector<TextFold> folds = control.folds();
    folds[1].collapsed = true;
    const std::size_t collapsedStart = folds[1].start;
    control.setFolds(folds);
    control.model().insert(0, u"// comment\n");
    EXPECT_EQ(passes, 2);
    ASSERT_EQ(control.folds().size(), 2u);
    EXPECT_FALSE(control.folds()[0].collapsed);
    EXPECT_TRUE(control.folds()[1].collapsed);
    EXPECT_EQ(control.folds()[1].start, collapsedStart + 11);
}

TEST(HighlightController, ATextThatCantBeAnalyzedKeepsTheFoldsItHas)
{
    newui::TextFoldingControl control;
    control.setModel(new newui::text::HistoryTextModel());
    bool valid = true;
    HighlightController highlight(control, [&valid](const std::wstring& text) {
        HighlightResult result = analyzeCpp(text);
        result.foldsValid = valid;
        if (!valid) {
            result.folds.clear();
        }
        return result;
    });

    control.setText(u"void a() {\n  x();\n}\n");
    ASSERT_EQ(control.folds().size(), 1u);
    valid = false;
    control.model().insert(0, u"//\n");
    ASSERT_EQ(control.folds().size(), 1u) << "kept, and moved along with the edit";
    EXPECT_EQ(control.folds()[0].start, 10u + 3u);
}

// ---- CppEditor ---------------------------------------------------------------------------------

namespace
{
    struct CppFile
    {
        explicit CppFile(const std::string& contents)
            : path(std::filesystem::temp_directory_path() / "cpp_editor_test_sample.cpp")
        {
            std::ofstream out(path, std::ios::binary);
            out << contents;
        }
        ~CppFile() { std::error_code ignored; std::filesystem::remove(path, ignored); }
        std::wstring wide() const { return path.wstring(); }
        std::string read() const
        {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::filesystem::path path;
    };

    constexpr const char* kSample =
        "#include <vector>\n"
        "int main() {\n"
        "    /* note\n"
        "       more */\n"
        "    return 0;\n"
        "}\n";
}

TEST(CppEditor, HostsTheSourceInAScrollViewWithNoOutlinePane)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_NE(editor.textControl(), nullptr);
    ASSERT_NE(editor.scrollView(), nullptr);
    EXPECT_EQ(root->findView("cppEditorOutline"), nullptr) << "the outline is the Solution Explorer's Symbols view";

    // The text control sits inside a ScrollView (which may hold it in an inner viewport view).
    auto scrolledBy = [](newui::View* view) {
        for (newui::View* up = view != nullptr ? view->parent() : nullptr; up != nullptr; up = up->parent()) {
            if (auto* scroll = dynamic_cast<newui::ScrollView*>(up)) {
                return scroll;
            }
        }
        return static_cast<newui::ScrollView*>(nullptr);
    };
    EXPECT_EQ(scrolledBy(editor.textControl()), editor.scrollView());
    // Edits are remembered.
    editor.textControl()->setText(u"x");
    editor.textControl()->model().insert(1, u"y");
    EXPECT_TRUE(editor.textControl()->canUndo());
}

namespace {
    // The editor holding a four-line text with squiggles on lines 2 and 4 (1-based), as a finished highlight
    // pass would leave it - the ranges are set by hand so no parse decides what the problems are.
    struct EditorWithProblems
    {
        newui::RootView* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
        CodeToolsVsix::CppEditor editor{ root };

        EditorWithProblems()
        {
            editor.textControl()->setText(u"int a;\nint b = ;\nint c;\nint d = e;\n");
            editor.textControl()->setStyledRanges({
                { 15, 1, CodeToolsVsix::kProblemStyleName, "expected expression" },
                { 32, 1, CodeToolsVsix::kWarningStyleName, "unused" } });
            editor.statusBar()->refresh();
        }
        void caretAt(std::size_t offset)
        {
            editor.textControl()->selection().clear();
            editor.textControl()->caret().setPosition(newui::text::TextPosition(offset));
        }
    };
}

TEST(CppEditor, AStatusRowShowsTheCaretsLineAndColumn)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_NE(editor.statusBar(), nullptr);
    editor.textControl()->setText(u"int a;\nint b = ;\n");

    editor.textControl()->caret().setPosition(newui::text::TextPosition(0));
    EXPECT_EQ(editor.statusBar()->positionText(), "  Ln 1, Col 1");
    editor.textControl()->caret().setPosition(newui::text::TextPosition(11));   // the ' ' before '='
    EXPECT_EQ(editor.statusBar()->positionText(), "  Ln 2, Col 5");
}

TEST(CppEditor, WithNoProblemsThereIsNoNavigatorAndNoProblemTicks)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int a;\n");
    editor.statusBar()->refresh();

    EXPECT_FALSE(editor.statusBar()->navigatorVisible());
    EXPECT_EQ(editor.statusBar()->summaryText(), "");
    EXPECT_FALSE(editor.findReplace()->minimap()->isVisible());
}

TEST(CppEditor, TheStatusRowCountsTheProblemsAndSaysWhichOneTheCaretIsOn)
{
    EditorWithProblems fixture;
    CodeToolsVsix::EditorStatusBar& status = *fixture.editor.statusBar();

    ASSERT_EQ(status.problems().size(), 2u);
    EXPECT_TRUE(status.navigatorVisible());
    fixture.caretAt(0);   // line 1: not on a problem
    EXPECT_EQ(status.summaryText(), "2 problems");
    fixture.caretAt(15);  // line 2: the first
    EXPECT_EQ(status.summaryText(), "1 of 2 problems");
    fixture.caretAt(32);  // line 4: the second
    EXPECT_EQ(status.summaryText(), "2 of 2 problems");
}

TEST(CppEditor, NextAndPreviousProblemMoveTheCaretToTheLineWithOneWrapping)
{
    EditorWithProblems fixture;
    CodeToolsVsix::EditorStatusBar& status = *fixture.editor.statusBar();
    auto caretOffset = [&] { return fixture.editor.textControl()->caret().position().offset(); };

    fixture.caretAt(0);
    status.goToNextProblem();
    EXPECT_EQ(caretOffset(), 15u) << "line 2, at the squiggle";
    status.goToNextProblem();
    EXPECT_EQ(caretOffset(), 32u) << "line 4";
    status.goToNextProblem();
    EXPECT_EQ(caretOffset(), 15u) << "wrapped to the first";
    status.goToPreviousProblem();
    EXPECT_EQ(caretOffset(), 32u) << "wrapped back to the last";
    status.goToPreviousProblem();
    EXPECT_EQ(caretOffset(), 15u);
}

TEST(CppEditor, TheMinimapShowsATickPerProblemLineEvenWithFindClosed)
{
    EditorWithProblems fixture;
    CodeToolsVsix::MinimapStrip* minimap = fixture.editor.findReplace()->minimap();
    ASSERT_NE(minimap, nullptr);
    fixture.caretAt(15);

    EXPECT_FALSE(fixture.editor.findReplace()->isFindOpen());
    EXPECT_TRUE(minimap->isVisible());
    ASSERT_EQ(minimap->marks().size(), 2u);
    EXPECT_EQ(minimap->marks()[0].line, 1u);
    EXPECT_EQ(minimap->marks()[1].line, 3u);
    EXPECT_TRUE(minimap->marks()[0].current) << "the caret is on the first";
    EXPECT_FALSE(minimap->marks()[1].current);
}

TEST(CppEditor, HeatTicksAreBehindTheHostsAndTheProblems)
{
    EditorWithProblems fixture;
    CodeToolsVsix::MinimapStrip* minimap = fixture.editor.findReplace()->minimap();
    const auto lines = [&]() {
        std::string text;
        for (const CodeToolsVsix::MinimapStrip::Mark& mark : minimap->marks())
        {
            text += std::to_string(mark.line) + " ";
        }
        return text;
    };
    CodeToolsVsix::MinimapStrip::Mark heat;
    CodeToolsVsix::MinimapStrip::Mark host;
    heat.line = 2;
    fixture.editor.setHeatTicks({ heat });
    host.line = 0;
    fixture.editor.setHostMarks({}, { host });
    EXPECT_EQ(lines(), "2 0 1 3 ") << "drawn in this order: the last is in front";
    fixture.editor.setHostMarks({}, {});
    EXPECT_EQ(lines(), "2 1 3 ") << "a merge's marks go without the heat";
    fixture.editor.setHeatTicks({});
    EXPECT_EQ(lines(), "1 3 ");
}

TEST(CppEditor, FindingKeepsTheProblemTicksAndClosingFindKeepsTheStrip)
{
    EditorWithProblems fixture;
    CodeToolsVsix::FindReplaceController& find = *fixture.editor.findReplace();
    CodeToolsVsix::MinimapStrip* minimap = find.minimap();

    find.showFind();
    find.setQuery(L"int");
    EXPECT_GT(minimap->marks().size(), 2u) << "the matches too, over the problem ticks";
    EXPECT_EQ(minimap->marks()[0].line, 1u) << "the problem ticks come first";

    find.close();
    EXPECT_TRUE(minimap->isVisible()) << "still two problems";
    EXPECT_EQ(minimap->marks().size(), 2u);
}

TEST(CppEditor, TheProblemTicksGoWhenTheProblemsDo)
{
    EditorWithProblems fixture;
    ASSERT_TRUE(fixture.editor.findReplace()->minimap()->isVisible());

    fixture.editor.textControl()->setStyledRanges({});
    fixture.editor.statusBar()->refresh();
    EXPECT_FALSE(fixture.editor.statusBar()->navigatorVisible());
    EXPECT_FALSE(fixture.editor.findReplace()->minimap()->isVisible());
}

TEST(CppEditor, TheSourceDoesNotWrapAndAVeryLongLineMakesItScrollSideways)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_NE(editor.textControl(), nullptr);
    ASSERT_NE(editor.scrollView(), nullptr);
    EXPECT_FALSE(editor.textControl()->wordWrap());

    // Short lines fit: nothing to scroll sideways.
    editor.textControl()->setText(u"int x = 1;\nint y = 2;\n");
    editor.scrollView()->updateLayout();
    EXPECT_FALSE(editor.scrollView()->hBar()->isVisible());
    const float oneRow = editor.textControl()->contentSize().height;

    // A line far wider than the pane: still one row, and now there is a horizontal scrollbar.
    editor.textControl()->setText(u"int x = " + std::u16string(600, u'1') + u";\nint y = 2;\n");
    editor.scrollView()->updateLayout();
    EXPECT_TRUE(editor.scrollView()->hBar()->isVisible());
    EXPECT_FLOAT_EQ(editor.textControl()->contentSize().height, oneRow) << "wrapping would have made it taller";
}

TEST(CppEditor, LoadingAFileShowsItHighlightedAndFoldable)
{
    CppFile file(kSample);
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    EXPECT_EQ(newui::utf16ToUtf8(editor.textControl()->text()), std::string(kSample));
    EXPECT_FALSE(editor.isDirty());
    EXPECT_FALSE(editor.textControl()->canUndo()) << "loading isn't an edit";

    const std::wstring text = newui::toWideString(editor.textControl()->text());
    const newui::text::TextColorRun* directive = runAt(editor.textControl()->colorRuns(), 0);
    ASSERT_NE(directive, nullptr);
    EXPECT_EQ(directive->color, themeColor(lex::StyleId::Preprocessor));
    const newui::text::TextColorRun* keyword = runAt(editor.textControl()->colorRuns(), text.find(L"int"));
    ASSERT_NE(keyword, nullptr);
    EXPECT_EQ(keyword->color, themeColor(lex::StyleId::Keyword));
    const newui::text::TextColorRun* comment = runAt(editor.textControl()->colorRuns(), text.find(L"more"));
    ASSERT_NE(comment, nullptr);
    EXPECT_EQ(comment->color, themeColor(lex::StyleId::Comment));

    // The function body and the two-line comment.
    EXPECT_EQ(editor.textControl()->folds().size(), 2u);
}

TEST(CppEditor, EditsMarkItDirtyUndoAndRedoWorkAndSaveWritesTheText)
{
    CppFile file(kSample);
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    editor.textControl()->model().insert(0, u"// header\n");
    EXPECT_TRUE(editor.isDirty());
    EXPECT_EQ(newui::toWideString(editor.textControl()->text()).rfind(L"// header\n", 0), 0u);

    EXPECT_TRUE(editor.execCommand(EditorCommand::Undo, 0, nullptr));
    EXPECT_EQ(newui::utf16ToUtf8(editor.textControl()->text()), std::string(kSample));
    EXPECT_FALSE(editor.execCommand(EditorCommand::Undo, 0, nullptr)) << "nothing left to undo";
    EXPECT_TRUE(editor.execCommand(EditorCommand::Redo, 0, nullptr));
    EXPECT_EQ(newui::toWideString(editor.textControl()->text()).rfind(L"// header\n", 0), 0u);

    ASSERT_TRUE(editor.save(file.wide().c_str(), file.wide().size()));
    EXPECT_FALSE(editor.isDirty());
    EXPECT_EQ(file.read(), "// header\n" + std::string(kSample));
}

TEST(CppEditor, AnOpenEditorIsTheLiveTextForDocumentEditServiceNotTheDiskCopy)
{
    using namespace CodeToolsVsix;
    CppFile file(kSample);
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    editor.textControl()->model().insert(0, u"// unsaved\n");  // not on disk

    DocumentSnapshot snap;
    documentEditService().getText(file.path, [&](EditStatus, DocumentSnapshot s) { snap = std::move(s); });
    EXPECT_EQ(snap.text, L"// unsaved\n" + utf8ToWide(kSample));
    EXPECT_EQ(file.read(), std::string(kSample));

    EditStatus status = EditStatus::Rejected;
    documentEditService().applyEdits(file.path, snap.version, { { 0, 0, L"// planned\n" } },
        [&](EditStatus s) { status = s; });
    EXPECT_EQ(status, EditStatus::Ok);
    EXPECT_EQ(editor.textControl()->text(), u"// planned\n// unsaved\n" + newui::utf8ToUtf16(kSample));
    EXPECT_EQ(file.read(), std::string(kSample)) << "the disk copy is never touched";
}

TEST(CppEditor, EditsFromTheServiceAreOneUndoStepAndBumpTheVersion)
{
    using namespace CodeToolsVsix;
    CppFile file("abc\ndef\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    const DocumentSnapshot before = editor.snapshot();
    ASSERT_EQ(editor.applyEdits(before.version, { { 0, 0, L"1" }, { 4, 0, L"2" }, { 8, 0, L"3" } }), EditStatus::Ok);
    EXPECT_EQ(editor.textControl()->text(), u"1abc\n2def\n3");
    EXPECT_NE(editor.snapshot().version, before.version);

    EXPECT_TRUE(editor.execCommand(EditorCommand::Undo, 0, nullptr));
    EXPECT_EQ(editor.textControl()->text(), u"abc\ndef\n") << "all three edits undo together";
    EXPECT_FALSE(editor.execCommand(EditorCommand::Undo, 0, nullptr));
}

TEST(CppEditor, ServiceEditOffsetsAreUtf16UnitsSoAnEmojiCountsAsTwo)
{
    using namespace CodeToolsVsix;
    // "é" is one unit, the emoji a surrogate pair (two).
    CppFile file("// \xC3\xA9 \xF0\x9F\x98\x80 end\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    const DocumentSnapshot snap = editor.snapshot();
    const std::size_t end = snap.text.find(L"end");
    ASSERT_EQ(end, 8u);
    ASSERT_EQ(editor.applyEdits(snap.version, { { end, 3, L"END" } }), EditStatus::Ok);
    EXPECT_EQ(editor.textControl()->text(), u"// \u00E9 \U0001F600 END\n");

    // An offset between the two halves of the emoji is refused and changes nothing.
    const std::wstring current = newui::toWideString(editor.textControl()->text());
    EXPECT_EQ(editor.applyEdits(editor.snapshot().version, { { 6, 0, L"x" } }), EditStatus::InvalidEdit);
    EXPECT_EQ(editor.textControl()->text(), newui::fromWide(current));
}

TEST(CppEditor, AStaleVersionAfterTypingIsRefusedAndChangesNothing)
{
    using namespace CodeToolsVsix;
    CppFile file("abc");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CppEditor editor(root);
    ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));

    const std::uint64_t planned = editor.snapshot().version;
    editor.textControl()->model().insert(0, u"typed ");  // the user types after the plan was made
    EXPECT_EQ(editor.applyEdits(planned, { { 0, 0, L"X" } }), EditStatus::VersionMismatch);
    EXPECT_EQ(editor.textControl()->text(), u"typed abc");
}

TEST(CppEditor, ItStopsBeingReachableThroughTheServiceOnceDestroyed)
{
    using namespace CodeToolsVsix;
    CppFile file("on disk");
    {
        auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
        CppEditor editor(root);
        ASSERT_TRUE(editor.load(file.wide().c_str(), file.wide().size()));
        editor.textControl()->model().insert(0, u"edited ");

        DocumentSnapshot open;
        documentEditService().getText(file.path, [&](EditStatus, DocumentSnapshot s) { open = std::move(s); });
        EXPECT_EQ(open.text, L"edited on disk");
    }

    DocumentSnapshot afterClose;
    documentEditService().getText(file.path, [&](EditStatus, DocumentSnapshot s) { afterClose = std::move(s); });
    EXPECT_EQ(afterClose.text, L"on disk");
}

TEST(CppEditor, CopyCutAndPasteActOnTheSourceText)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTestRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int value = 1;");

    editor.textControl()->selection().setRange(newui::text::TextRange(4, 5));   // "value"
    ASSERT_TRUE(editor.execCommand(EditorCommand::Copy, 0, nullptr));
    std::u16string onClipboard;
    ASSERT_TRUE(newui::ClipboardManager::getText(onClipboard));
    EXPECT_EQ(onClipboard, u"value");

    ASSERT_TRUE(editor.execCommand(EditorCommand::Cut, 0, nullptr));
    EXPECT_EQ(editor.textControl()->text(), u"int  = 1;");
    ASSERT_TRUE(editor.execCommand(EditorCommand::Paste, 0, nullptr));
    EXPECT_EQ(editor.textControl()->text(), u"int value = 1;");
}

// ---- syntax-error squiggles ----------------------------------------------------------------------

namespace
{
    cpptools::Diagnostic diagnostic(const char* message, const char* category, std::size_t offset, std::size_t rangeEnd = 0,
        cpptools::Severity severity = cpptools::Severity::Error, bool fromMainFile = true)
    {
        cpptools::Diagnostic d;
        d.message = message;
        d.category = category;
        d.location.offset = offset;
        d.rangeEndOffset = rangeEnd;
        d.severity = severity;
        d.fromMainFile = fromMainFile;
        return d;
    }

    std::vector<std::pair<std::size_t, std::size_t>> spans(const std::vector<newui::text::TextStyleRange>& ranges)
    {
        std::vector<std::pair<std::size_t, std::size_t>> out;
        for (const newui::text::TextStyleRange& range : ranges) {
            EXPECT_EQ(range.style, CodeToolsVsix::kProblemStyleName);
            out.emplace_back(range.start, range.length);
        }
        return out;
    }
}

TEST(CppDiagnostics, ByteOffsetsMapToUtf16Offsets)
{
    using CodeToolsVsix::utf8ToWideOffsets;
    const std::wstring ascii = L"int x;";
    EXPECT_EQ(utf8ToWideOffsets("int x;", ascii, { 0, 4, 6, 99 }), (std::vector<std::size_t>{ 0, 4, 6, 6 }));

    // "\u00e9" is two UTF-8 bytes, one UTF-16 unit; U+1F600 is four bytes and a surrogate pair.
    const std::wstring wide = L"\u00e9=\U0001F600;";
    const std::string utf8 = CodeToolsVsix::wideToUtf8(wide);
    ASSERT_EQ(utf8.size(), 2u + 1u + 4u + 1u);
    EXPECT_EQ(utf8ToWideOffsets(utf8, wide, { 0, 2, 3, 7, 8 }), (std::vector<std::size_t>{ 0, 1, 2, 4, 5 }));
    // Given out of order and repeated.
    EXPECT_EQ(utf8ToWideOffsets(utf8, wide, { 7, 2, 7, 0 }), (std::vector<std::size_t>{ 4, 1, 4, 0 }));
}

TEST(TextEncoding, Utf8LengthsAndOffsetsAgreeWithAConversion)
{
    using CodeToolsVsix::utf16OffsetsOf;
    using CodeToolsVsix::utf8LengthOf;
    // ASCII, 2 bytes, 3 bytes, a surrogate pair, a lone high and a lone low surrogate (3 bytes each, U+FFFD).
    std::wstring wide = L"a\u00e9\u20ac\U0001F600b";
    wide += static_cast<wchar_t>(0xD800);
    wide += L"c";
    wide += static_cast<wchar_t>(0xDC00);
    const std::string utf8 = CodeToolsVsix::wideToUtf8(wide);
    EXPECT_EQ(utf8LengthOf(wide, wide.size()), utf8.size());
    EXPECT_EQ(utf8LengthOf(wide, 999), utf8.size());
    for (std::size_t i = 0; i <= wide.size(); ++i) {
        if (i == 4) {
            continue;   // between the pair's halves: not a character boundary
        }
        EXPECT_EQ(utf8LengthOf(wide, i), CodeToolsVsix::wideToUtf8(wide.substr(0, i)).size()) << "at " << i;
    }

    // a=0 e-acute=1 euro=3 pair=6 b=10 lone-high=11 c=14 lone-low=15 end=18
    EXPECT_EQ(utf16OffsetsOf(wide, { 0, 1, 3, 6, 10, 11, 14, 15, 18, 99 }),
        (std::vector<std::size_t>{ 0, 1, 2, 3, 5, 6, 7, 8, 9, 9 }));
    EXPECT_EQ(utf16OffsetsOf(wide, { 10, 1, 10, 0 }), (std::vector<std::size_t>{ 5, 1, 5, 0 }));
    EXPECT_TRUE(utf16OffsetsOf(wide, {}).empty());
}

TEST(CppDiagnostics, ASquigglePointsAtTheTokenOrTheTokenBeforeAGap)
{
    using CodeToolsVsix::diagnosticRanges;
    // "expected ';'" is reported in the gap right after `1`.
    const std::wstring text = L"int x = 1 // note\nint y;\n";
    const std::string utf8 = CodeToolsVsix::wideToUtf8(text);
    EXPECT_EQ(spans(diagnosticRanges(text, utf8, { diagnostic("expected ';'", "Parse Issue", 9) })),
        (std::vector<std::pair<std::size_t, std::size_t>>{ { 8, 1 } })) << "the `1`, not the whitespace";

    // At a token: that token.
    const std::wstring broken = L"int x = ;\n";
    EXPECT_EQ(spans(diagnosticRanges(broken, CodeToolsVsix::wideToUtf8(broken), { diagnostic("expected expression", "Parse Issue", 8) })),
        (std::vector<std::pair<std::size_t, std::size_t>>{ { 8, 1 } }));

    // A diagnostic with a range covers it.
    EXPECT_EQ(spans(diagnosticRanges(text, utf8, { diagnostic("bad", "Lexical or Preprocessor Issue", 4, 9) })),
        (std::vector<std::pair<std::size_t, std::size_t>>{ { 4, 5 } }));

    // At the very end of the text: the last significant token.
    const std::wstring open = L"void f() {\n";
    EXPECT_EQ(spans(diagnosticRanges(open, CodeToolsVsix::wideToUtf8(open), { diagnostic("expected '}'", "Parse Issue", 11) })),
        (std::vector<std::pair<std::size_t, std::size_t>>{ { 9, 1 } }));

    // Two diagnostics on the same spot are one squiggle.
    EXPECT_EQ(diagnosticRanges(open, CodeToolsVsix::wideToUtf8(open), { diagnostic("a", "Parse Issue", 11), diagnostic("b", "Parse Issue", 11) }).size(), 1u);
}

TEST(CppDiagnostics, ADiagnosticsMessageRidesOnItsRangeToBeShownAfterTheLine)
{
    using CodeToolsVsix::diagnosticRanges;
    const std::wstring text = L"int x = ;\n";
    const auto ranges = diagnosticRanges(text, CodeToolsVsix::wideToUtf8(text), { diagnostic("expected expression", "Parse Issue", 8) });

    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].annotation, "expected expression");
}

TEST(CppDiagnostics, WhenAnErrorAndAWarningShareASpotTheErrorsMessageIsTheOneShown)
{
    using CodeToolsVsix::diagnosticRanges;
    const std::wstring text = L"int x = ;\n";
    const std::string utf8 = CodeToolsVsix::wideToUtf8(text);
    const auto ranges = diagnosticRanges(text, utf8, {
        diagnostic("a warning", "Parse Issue", 8, 0, cpptools::Severity::Warning),
        diagnostic("an error", "Parse Issue", 8) });

    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].style, CodeToolsVsix::kProblemStyleName);
    EXPECT_EQ(ranges[0].annotation, "an error");
}

TEST(CppDiagnostics, TheProblemAndWarningStylesTintTheirWholeLine)
{
    const auto sheet = CodeToolsVsix::highlightStyleSheet(lex::Theme::light());
    ASSERT_NE(sheet->style(CodeToolsVsix::kProblemStyleName), nullptr);
    ASSERT_NE(sheet->style(CodeToolsVsix::kWarningStyleName), nullptr);
    EXPECT_FALSE(sheet->style(CodeToolsVsix::kProblemStyleName)->lineBackgroundColor().isNull());
    EXPECT_FALSE(sheet->style(CodeToolsVsix::kWarningStyleName)->lineBackgroundColor().isNull());
    // Translucent, so the text and the current-line highlight still read through it.
    EXPECT_LT(sheet->style(CodeToolsVsix::kProblemStyleName)->lineBackgroundColor().a, 0.5f);
}

TEST(CppDiagnostics, OnlySyntaxLevelErrorsInTheMainFileAreShownByDefault)
{
    using CodeToolsVsix::DiagnosticFilter;
    using CodeToolsVsix::diagnosticRanges;
    const std::wstring text = L"#include <x.h>\nint a = b;\nint c = ;\n";
    const std::string utf8 = CodeToolsVsix::wideToUtf8(text);
    const std::vector<cpptools::Diagnostic> all = {
        diagnostic("'x.h' file not found", "Lexical or Preprocessor Issue", 9, 14),
        diagnostic("use of undeclared identifier 'b'", "Semantic Issue", 24),
        diagnostic("expected expression", "Parse Issue", 34),
        diagnostic("unused variable", "Parse Issue", 20, 0, cpptools::Severity::Warning),
        diagnostic("in an include", "Parse Issue", 20, 0, cpptools::Severity::Error, false),
        diagnostic("previous declaration is here", "Parse Issue", 20, 0, cpptools::Severity::Note),
    };
    DiagnosticFilter errorsOnly;
    errorsOnly.warnings = false;
    EXPECT_EQ(spans(diagnosticRanges(text, utf8, all, errorsOnly)), (std::vector<std::pair<std::size_t, std::size_t>>{ { 34, 1 } }));

    DiagnosticFilter everything;
    everything.syntaxOnly = false;
    everything.warnings = false;
    EXPECT_EQ(diagnosticRanges(text, utf8, all, everything).size(), 3u) << "the include, the undeclared name and the syntax error";
    everything.warnings = true;
    EXPECT_EQ(diagnosticRanges(text, utf8, all, everything).size(), 4u) << "and the warning";
}

TEST(CppDiagnostics, ARealParseReportsTheFunctionsInUtf16Offsets)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    // A non-ASCII character first (2 UTF-8 bytes, 1 UTF-16 unit): the extents must still land on the text.
    const std::wstring text = L"// " + std::wstring(1, wchar_t(0x00E9)) + L"\nint twice(int a) { return a * 2; }\nstruct S { void run() {} };\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    const auto* analysis = std::any_cast<CodeToolsVsix::CppAnalysis>(&overlay.extra);
    ASSERT_NE(analysis, nullptr);
    const std::vector<CodeToolsVsix::FunctionRange>* functions = &analysis->functions;
    ASSERT_EQ(functions->size(), 2u);
    EXPECT_EQ((*functions)[0].name, L"twice");
    EXPECT_EQ(text.substr((*functions)[0].start, (*functions)[0].end - (*functions)[0].start), L"int twice(int a) { return a * 2; }");
    EXPECT_EQ((*functions)[1].name, L"S::run");
}

TEST(CppDiagnostics, ARealParseSquigglesTheSyntaxError)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    const std::wstring text = L"int main() {\n  int x = ;\n  return 0;\n}\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);

    ASSERT_EQ(overlay.ranges.size(), 1u);
    EXPECT_EQ(overlay.ranges[0].style, CodeToolsVsix::kProblemStyleName);
    EXPECT_EQ(overlay.ranges[0].start, text.find(L';'));
    EXPECT_EQ(overlay.ranges[0].length, 1u);

    EXPECT_TRUE(CodeToolsVsix::analyzeCppDiagnostics(L"int main() { return 0; }\n", document).ranges.empty());
}

TEST(CppDiagnostics, NonAsciiTextBeforeTheErrorDoesNotShiftTheSquiggle)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    const std::wstring text = L"// caf\u00e9 \U0001F600 na\u00efve\nint x = ;\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    ASSERT_EQ(overlay.ranges.size(), 1u);
    EXPECT_EQ(overlay.ranges[0].start, text.rfind(L';'));
}

TEST(CppDiagnostics, AMissingIncludeNeitherHidesSyntaxErrorsNorIsReportedItself)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    const std::wstring text = L"#include <no_such_header_anywhere.h>\nstd::vector<int> v;\nint x = ;\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    // Only the real syntax error: not the include, and not "undeclared identifier std".
    ASSERT_EQ(overlay.ranges.size(), 1u);
    EXPECT_EQ(overlay.ranges[0].start, text.rfind(L';'));

    CodeToolsVsix::DiagnosticFilter everything;
    everything.syntaxOnly = false;
    EXPECT_GT(CodeToolsVsix::analyzeCppDiagnostics(text, document, everything).ranges.size(), 1u);
}

TEST(CppDiagnostics, ThePapersOwnExampleIsFlagged)
{
    // What was typed into the editor without any squiggle appearing.
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    const std::wstring text = L"namespace lex {fsd fs fsdf\n\nnamespace cpp {\n}\n}\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    EXPECT_FALSE(overlay.ranges.empty());
}

TEST(CppDiagnostics, WarningsGetTheirOwnStyleAndAnErrorOnTheSameSpotWins)
{
    using CodeToolsVsix::diagnosticRanges;
    const std::wstring text = L"#include <x.h> junk more\nint a;\n";
    const std::string utf8 = CodeToolsVsix::wideToUtf8(text);

    // Junk after an #include is reported at the gap before it: the warning covers the junk, to the end of the line.
    auto ranges = diagnosticRanges(text, utf8, { diagnostic("extra tokens at end of #include directive", "Lexical or Preprocessor Issue", 14, 0, cpptools::Severity::Warning) });
    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].style, CodeToolsVsix::kWarningStyleName);
    EXPECT_EQ(ranges[0].start, 15u);
    EXPECT_EQ(ranges[0].length, 9u);   // "junk more"

    // A warning and an error on the same token: one squiggle, red.
    ranges = diagnosticRanges(text, utf8, {
        diagnostic("a warning", "Parse Issue", 4, 0, cpptools::Severity::Warning),
        diagnostic("an error", "Parse Issue", 4) });
    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].style, CodeToolsVsix::kProblemStyleName);

    // Semantic warnings (unused variables and the like) stay hidden with the semantic errors.
    EXPECT_TRUE(diagnosticRanges(text, utf8, { diagnostic("unused variable 'a'", "Semantic Issue", 30, 0, cpptools::Severity::Warning) }).empty());
}

TEST(CppDiagnostics, JunkAfterAnIncludeIsAGreenSquiggleOnTheJunkAndTheMissingHeaderIsNotReported)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    const std::wstring text = L"#include <no_such_header_at_all.h> zsd;klfjsl;dl\nint a;\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    ASSERT_EQ(overlay.ranges.size(), 1u);
    EXPECT_EQ(overlay.ranges[0].style, CodeToolsVsix::kWarningStyleName);
    EXPECT_EQ(overlay.ranges[0].start, text.find(L"zsd"));
    EXPECT_EQ(overlay.ranges[0].length, std::wstring(L"zsd;klfjsl;dl").size());
}

// ---- shifting ranges through an edit ------------------------------------------------------------

namespace
{
    using Ranges = std::vector<newui::text::TextStyleRange>;

    Ranges shifted(const std::wstring& before, const std::wstring& after, const Ranges& ranges)
    {
        return CodeToolsVsix::shiftRangesThroughEdit(ranges, newui::text::PieceTree(newui::fromWide(before)), newui::text::PieceTree(newui::fromWide(after)));
    }

    newui::text::TextStyleRange range(std::size_t start, std::size_t length)
    {
        return { start, length, "problem" };
    }
}

TEST(ShiftRanges, RangesBeforeAnEditStayAndRangesAfterItMove)
{
    const std::wstring before = L"aaa bbb ccc";
    // Insert 3 characters in the middle.
    Ranges result = shifted(before, L"aaa bbbXYZ ccc", { range(0, 3), range(8, 3) });
    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[0].start, 0u);
    EXPECT_EQ(result[1].start, 11u);

    // Delete 4 at the start.
    result = shifted(before, L"bbb ccc", { range(4, 3), range(8, 3) });
    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[0].start, 0u);
    EXPECT_EQ(result[1].start, 4u);
}

TEST(ShiftRanges, ARangeTouchingTheEditIsDropped)
{
    const std::wstring before = L"aaa bbb ccc";
    EXPECT_TRUE(shifted(before, L"aaa bXb ccc", { range(4, 3) }).empty()) << "an edit inside it";
    EXPECT_TRUE(shifted(before, L"aaa  ccc", { range(4, 3) }).empty()) << "an edit that removes it";
    EXPECT_TRUE(shifted(before, L"aaa bbbXX ccc", { range(4, 6) }).empty()) << "an edit in its middle-to-end";
    EXPECT_EQ(shifted(before, before, { range(4, 3) }).size(), 1u) << "no edit, no change";
}

TEST(ShiftRanges, AnInsertRightBeforeOrRightAfterARangeKeepsIt)
{
    const std::wstring before = L"aaa bbb ccc";
    Ranges result = shifted(before, L"// x\naaa bbb ccc", { range(4, 3) });
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result[0].start, 9u);
    result = shifted(before, L"aaa bbb ccc!", { range(4, 3) });
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result[0].start, 4u);
    EXPECT_EQ(result[0].length, 3u);
}

// ---- the two passes together ---------------------------------------------------------------------

namespace
{
    template <typename Fn>
    void onLoop(newui::RunLoop& loop, Fn fn)
    {
        std::promise<void> done;
        loop.post([&]() { fn(); done.set_value(); });
        done.get_future().wait();
    }
}

TEST(HighlightController, ASlowOverlayIsKeptAndMovedAlongWhileTheFastPassRunsAgain)
{
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();

    std::atomic<int> overlayRuns{ 0 };
    std::unique_ptr<newui::TextFoldingControl> control;
    std::unique_ptr<HighlightController> highlight;
    std::atomic<int> colorPasses{ 0 };
    onLoop(loop, [&]() {
        control = std::make_unique<newui::TextFoldingControl>();
        control->setModel(new newui::text::HistoryTextModel());
        highlight = std::make_unique<HighlightController>(*control, &analyzeCpp);
        highlight->setDelay(std::chrono::milliseconds(5));
        // The "slow" pass: squiggles wherever the text says BAD, after a pause and a slow analysis.
        highlight->setOverlayAnalyzer([&overlayRuns](const std::wstring& text) {
            ++overlayRuns;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CodeToolsVsix::HighlightOverlay overlay;
            const std::size_t at = text.find(L"BAD");
            if (at != std::wstring::npos) {
                overlay.ranges.push_back({ at, 3, CodeToolsVsix::kProblemStyleName });
            }
            return overlay;
        }, std::chrono::milliseconds(20));
        highlight->setOnApplied([&colorPasses](HighlightResult&) { ++colorPasses; });
        control->setText(u"int BAD = 1;\n");
    });

    auto squiggleStart = [&]() {
        std::size_t start = static_cast<std::size_t>(-1);
        onLoop(loop, [&]() {
            if (!control->decorations().empty()) {
                start = control->decorations()[0].start;
            }
        });
        return start;
    };

    // Wait for the slow overlay to land.
    std::size_t start = static_cast<std::size_t>(-1);
    for (int i = 0; i < 200 && start == static_cast<std::size_t>(-1); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        start = squiggleStart();
    }
    ASSERT_EQ(start, 4u);

    // Now an edit above it: the fast pass lands well before the slow one, and must not lose the
    // squiggle - it comes back moved along by the length of what was inserted.
    int passesBefore = 0;
    onLoop(loop, [&]() {
        passesBefore = colorPasses;
        control->model().insert(0, u"// note\n");
    });
    bool fastPassLanded = false;
    std::size_t movedStart = static_cast<std::size_t>(-1);
    for (int i = 0; i < 100 && !fastPassLanded; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        onLoop(loop, [&]() { fastPassLanded = colorPasses > passesBefore; });
    }
    ASSERT_TRUE(fastPassLanded);
    movedStart = squiggleStart();
    EXPECT_EQ(movedStart, 4u + 8u) << "still there, shifted by the inserted comment line";

    // (and the slow pass, when it lands, agrees)
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    EXPECT_EQ(squiggleStart(), 4u + 8u);
    EXPECT_GE(overlayRuns.load(), 2);

    onLoop(loop, [&]() { highlight.reset(); control.reset(); });
    loop.quit();
    loopThread.thread.join();
}

TEST(HighlightController, OccurrenceRequestsRunOffTheLoopAndOnlyTheLatestIsShown)
{
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();

    std::unique_ptr<newui::TextFoldingControl> control;
    std::unique_ptr<HighlightController> highlight;
    std::atomic<int> runs{ 0 };
    std::atomic<bool> release{ false };
    // A query that marks [start, start + 1) once release is set.
    auto query = [&](std::size_t start) {
        return [&, start](const std::wstring&) {
            ++runs;
            while (!release) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return std::vector<newui::text::TextStyleRange>{ { start, 1, CodeToolsVsix::kOccurrenceStyleName } };
        };
    };
    auto shownStart = [&]() {
        std::size_t start = static_cast<std::size_t>(-1);
        onLoop(loop, [&]() {
            const auto& layer = control->styleLayer(HighlightController::kOccurrenceLayer);
            if (!layer.empty()) {
                start = layer[0].start;
            }
        });
        return start;
    };
    auto settle = [&]() {
        for (int i = 0; i < 50; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            onLoop(loop, []() {});
        }
    };

    onLoop(loop, [&]() {
        control = std::make_unique<newui::TextFoldingControl>();
        control->setModel(new newui::text::HistoryTextModel());
        highlight = std::make_unique<HighlightController>(*control, &CodeToolsVsix::analyzePlainText);
        control->setText(u"abcdefgh\n");
        // The first runs (blocked); the next two arrive meanwhile and collapse into the last.
        highlight->requestOccurrenceRanges(query(1));
        highlight->requestOccurrenceRanges(query(2));
        highlight->requestOccurrenceRanges(query(3));
    });
    release = true;
    settle();
    EXPECT_EQ(shownStart(), 3u) << "the first request's result is stale, the second never ran";
    EXPECT_EQ(runs.load(), 2);

    // An edit while a query runs drops its result.
    release = false;
    onLoop(loop, [&]() {
        highlight->requestOccurrenceRanges(query(5));
        control->model().insert(8, u"x");
    });
    release = true;
    settle();
    EXPECT_EQ(shownStart(), 3u) << "unchanged: the edit made the result stale";

    // So does setting the ranges directly.
    release = false;
    onLoop(loop, [&]() {
        highlight->requestOccurrenceRanges(query(6));
        highlight->setOccurrenceRanges({});
    });
    release = true;
    settle();
    EXPECT_EQ(shownStart(), static_cast<std::size_t>(-1));

    onLoop(loop, [&]() { highlight.reset(); control.reset(); });
    loop.quit();
    loopThread.thread.join();
}

// ---- project compile flags ---------------------------------------------------------------------

namespace
{
    // proj/inc/foo.h, proj/src/a.cpp and a proj/build/compile_commands.json giving a.cpp "-I../inc".
    struct Project
    {
        Project()
            : root(std::filesystem::temp_directory_path() / ("cpp_editor_project_" + std::to_string(reinterpret_cast<std::uintptr_t>(this))))
        {
            std::filesystem::remove_all(root);
            write("proj/inc/foo.h", "struct Foo { int x; };\n");
            write("proj/src/a.cpp", "int placeholder;\n");
            std::string dir = (root / "proj" / "build").generic_string();
            std::string source = (root / "proj" / "src" / "a.cpp").generic_string();
            write("proj/build/compile_commands.json",
                "[{\"directory\": \"" + dir + "\", \"file\": \"" + source + "\", "
                "\"arguments\": [\"clang++\", \"-I../inc\", \"-std=c++17\", \"-c\", \"" + source + "\"]}]\n");
        }
        ~Project() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
        void write(const std::string& relative, const std::string& contents) const
        {
            const std::filesystem::path file = root / relative;
            std::filesystem::create_directories(file.parent_path());
            std::ofstream out(file, std::ios::binary);
            out << contents;
        }
        std::string source() const { return (root / "proj" / "src" / "a.cpp").string(); }
        std::filesystem::path root;
    };

    // Whether some squiggle starts within [at, at + length).
    bool squiggleAt(const std::vector<newui::text::TextStyleRange>& ranges, std::size_t at, std::size_t length = 1)
    {
        return std::any_of(ranges.begin(), ranges.end(), [&](const newui::text::TextStyleRange& range) {
            return range.start >= at && range.start < at + length;
        });
    }
}

TEST(CppProjectFlags, WithAProjectDatabaseSemanticErrorsAndMissingIncludesAreShownAndResolvedIncludesAreNot)
{
    Project project;
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    document->setPath(project.source());
    ASSERT_TRUE(document->flags().fromProject());

    const std::wstring text = L"#include \"foo.h\"\n#include \"missing.h\"\nint main() { undeclared_name(); Foo f; return f.x; }\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);

    EXPECT_TRUE(squiggleAt(overlay.ranges, text.find(L"missing.h") - 1, 11)) << "a real missing include (from the opening quote)";
    EXPECT_TRUE(squiggleAt(overlay.ranges, text.find(L"undeclared_name"), 15)) << "a semantic error";
    EXPECT_FALSE(squiggleAt(overlay.ranges, text.find(L"foo.h"), 5)) << "found through -I../inc";
    EXPECT_FALSE(squiggleAt(overlay.ranges, text.find(L"Foo f"), 3)) << "Foo is declared in foo.h";
    EXPECT_FALSE(squiggleAt(overlay.ranges, text.find(L"f.x"), 3));
}

TEST(CppProjectFlags, WithoutOneTheSameTextShowsOnlySyntaxErrors)
{
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();   // no path: the defaults
    const std::wstring text = L"#include \"foo.h\"\n#include \"missing.h\"\nint main() { undeclared_name(); Foo f; return f.x; }\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    EXPECT_TRUE(overlay.ranges.empty()) << "the missing includes and the cascade after them are all filtered";

    // ...unless asked not to follow project flags and to see everything.
    CodeToolsVsix::DiagnosticFilter everything;
    everything.syntaxOnly = false;
    EXPECT_FALSE(CodeToolsVsix::analyzeCppDiagnostics(text, document, everything).ranges.empty());
}

TEST(CppProjectFlags, SyntaxErrorsStillShowWithProjectFlags)
{
    Project project;
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    document->setPath(project.source());
    const std::wstring text = L"#include \"foo.h\"\nint x = ;\n";
    const CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    ASSERT_EQ(overlay.ranges.size(), 1u);
    EXPECT_EQ(overlay.ranges[0].start, text.rfind(L';'));
}

TEST(CppProjectFlags, ABorrowedHeaderGetsTheNearestSourcesFlags)
{
    Project project;
    project.write("proj/src/b.h", "#include \"foo.h\"\ninline Foo make() { return Foo{ 1 }; }\n");
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    document->setPath((project.root / "proj" / "src" / "b.h").string());
    const std::wstring text = L"#include \"foo.h\"\ninline Foo make() { return Foo{ 1 }; }\n";
    EXPECT_TRUE(CodeToolsVsix::analyzeCppDiagnostics(text, document).ranges.empty());
}

TEST(CppProjectFlags, AHeaderWithPragmaOnceGetsNoSquiggleWithOrWithoutAProject)
{
    const std::wstring text = L"#pragma once\nstruct A { int x; };\n";
    {
        Project project;
        project.write("proj/src/c.h", "#pragma once\n");
        auto document = std::make_shared<CodeToolsVsix::CppDocument>();
        document->setPath((project.root / "proj" / "src" / "c.h").string());
        EXPECT_TRUE(CodeToolsVsix::analyzeCppDiagnostics(text, document).ranges.empty()) << "with the project's flags";
    }
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    EXPECT_TRUE(CodeToolsVsix::analyzeCppDiagnostics(text, document).ranges.empty()) << "with the defaults";
}

// ---- the kept translation unit ------------------------------------------------------------------

TEST(CppProjectFlags, EachPassAfterTheFirstReparsesTheKeptTranslationUnit)
{
    Project project;
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    document->setPath(project.source());
    const std::wstring text = L"#include \"foo.h\"\nint main() { return 0; }\n";

    CodeToolsVsix::analyzeCppDiagnostics(text, document);
    CodeToolsVsix::analyzeCppDiagnostics(text + L"int more;\n", document);
    const CodeToolsVsix::HighlightOverlay third = CodeToolsVsix::analyzeCppDiagnostics(text + L"int more = ;\n", document);
    EXPECT_EQ(document->session().parseCount(), 1u);
    EXPECT_EQ(document->session().reparseCount(), 2u);
    // ...and the reparse still sees the new text.
    ASSERT_EQ(third.ranges.size(), 1u);
    EXPECT_EQ(third.ranges[0].start, (text + L"int more = ;\n").rfind(L';'));
}

TEST(CppProjectFlags, AnUnsavedBufferAlsoReparsesAndItsStandInFileIsRemoved)
{
    std::string standIn;
    {
        auto document = std::make_shared<CodeToolsVsix::CppDocument>();
        EXPECT_FALSE(document->hasPath());
        CodeToolsVsix::analyzeCppDiagnostics(L"int a;\n", document);
        CodeToolsVsix::analyzeCppDiagnostics(L"int a; int b;\n", document);
        EXPECT_EQ(document->session().parseCount(), 1u);
        EXPECT_EQ(document->session().reparseCount(), 1u);
        standIn = document->path();
        EXPECT_TRUE(std::filesystem::exists(standIn)) << "libclang needs the main file to exist to reuse a preamble";
        EXPECT_EQ(std::filesystem::path(standIn).extension(), ".cpp");
    }
    EXPECT_FALSE(std::filesystem::exists(standIn));
}

TEST(CppProjectFlags, SavingUnderANameStartsTheParseOverForThatFile)
{
    Project project;
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    CodeToolsVsix::analyzeCppDiagnostics(L"int a;\n", document);
    document->setPath(project.source());
    CodeToolsVsix::analyzeCppDiagnostics(L"int a;\n", document);
    EXPECT_EQ(document->session().parseCount(), 2u) << "a different file";
    EXPECT_TRUE(document->flags().fromProject());
}

// ---- Find / Replace / Go to line hosted by CppEditor ------------------------------------------------------

TEST(CppEditorFind, TheOverlaysAreLayoutIgnoredChildrenPaintedOnTopOfThePanes)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_NE(editor.findReplace(), nullptr);
    ASSERT_TRUE(editor.findReplace()->loaded());

    newui::SubView* findBar = editor.findReplace()->findBar();
    newui::SubView* goToBar = editor.findReplace()->goToBar();
    newui::SubView* minimap = editor.findReplace()->minimap();
    EXPECT_TRUE(findBar->isLayoutIgnored());
    EXPECT_TRUE(goToBar->isLayoutIgnored());
    ASSERT_NE(minimap, nullptr);
    EXPECT_TRUE(minimap->isLayoutIgnored());
    EXPECT_EQ(findBar->parent(), goToBar->parent());
    EXPECT_EQ(findBar->parent(), minimap->parent());

    // Last in the child order = drawn last = on top - of the source/outline panes for all three,
    // and of the minimap specifically for findBar/goToBar (minimap is added first among these
    // three so an open bar always reads on top where the two happen to overlap - a real, reported
    // bug when the minimap was added last and drew over the bar instead).
    const auto& children = findBar->parent()->childViews();
    ASSERT_GE(children.size(), 5u);
    EXPECT_EQ(children[children.size() - 3], minimap);
    EXPECT_EQ(children[children.size() - 2], findBar);
    EXPECT_EQ(children[children.size() - 1], goToBar);
}

TEST(CppEditorFind, AResizeRepositionsAnOpenOverlayAndMinimapAgainstTheNewBounds)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int path = 1;\nreturn path;\n");
    editor.textControl()->caret().setPosition(newui::text::TextPosition(6));

    ASSERT_TRUE(editor.execCommand(EditorCommand::Find, 0, nullptr));
    newui::SubView* findBar = editor.findReplace()->findBar();
    ASSERT_TRUE(findBar->isVisible());
    const newui::Rect placed = findBar->bounds();
    EXPECT_GT(placed.size().width, 0.0f);

    CodeToolsVsix::MinimapStrip* minimap = editor.findReplace()->minimap();
    ASSERT_TRUE(minimap->isVisible());
    const float placedMinimapRight = minimap->bounds().right();

    // The host re-runs its flex layout on a resize; the overlay/minimap aren't tracked children of
    // that layout themselves, but FindReplaceController's own onSizeChanged handler (on the
    // editor's ScrollView, not the host directly - see wire()'s own comment for why: a handler on
    // the host's onSizeChanged fires too early, before the host's own updateLayout() has resized
    // that ScrollView, leaving a stale viewport - a real, live-found bug this test now guards
    // against) re-places them against the new, much wider bounds.
    root->setBounds(newui::Rect(0, 0, 1900, 800));
    EXPECT_TRUE(findBar->isVisible());
    EXPECT_GT(minimap->bounds().right(), placedMinimapRight);
}

TEST(CppEditorFind, TheFindReplaceAndGotoLineCommandsOpenTheirOverlays)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int path = 1;\nreturn path;\n");
    editor.textControl()->caret().setPosition(newui::text::TextPosition(6));   // inside "path"
    CodeToolsVsix::FindReplaceController* find = editor.findReplace();

    EXPECT_FALSE(find->isFindOpen());
    EXPECT_TRUE(editor.execCommand(EditorCommand::Find, 0, nullptr));
    EXPECT_TRUE(find->isFindOpen());
    EXPECT_FALSE(find->isReplaceShown());
    EXPECT_EQ(find->query(), L"path");     // seeded from the token under the caret
    EXPECT_EQ(find->matches().size(), 2u);

    EXPECT_TRUE(editor.execCommand(EditorCommand::Replace, 0, nullptr));
    EXPECT_TRUE(find->isReplaceShown());

    EXPECT_TRUE(editor.execCommand(EditorCommand::GotoLine, 0, nullptr));   // no line named: opens the bar
    EXPECT_TRUE(find->isGoToLineOpen());
    EXPECT_FALSE(find->isFindOpen());
}

TEST(CppEditorFind, CommandArgumentsSeedTheSearchAndGoToALineDirectly)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int path = 1;\nreturn path;\n");
    CodeToolsVsix::FindReplaceController* find = editor.findReplace();

    const wchar_t search[] = L"return";
    const wchar_t replacement[] = L"yield";
    EditorCommandArgs args{ search, 6, replacement, 5, 0 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::Replace, 0, &args));
    EXPECT_EQ(find->query(), L"return");
    EXPECT_EQ(find->matches().size(), 1u);
    EXPECT_TRUE(find->replaceCurrent());
    EXPECT_EQ(editor.textControl()->text(), u"int path = 1;\nyield path;\n");

    EditorCommandArgs line{ nullptr, 0, nullptr, 0, 2 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::GotoLine, 0, &line));
    EXPECT_EQ(editor.textControl()->caret().position().offset(), 14u);   // the start of line 2
    EXPECT_FALSE(find->isGoToLineOpen());

    EditorCommandArgs past{ nullptr, 0, nullptr, 0, 99 };
    EXPECT_FALSE(editor.execCommand(EditorCommand::GotoLine, 0, &past));   // no such line: reported, not moved
}

TEST(CppEditorFind, HighlightLinesTintsTheNamedLinesUntilTheTextIsEdited)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int a;\r\ntemplate <class T>\r\nstruct Box {\r\n};\r\nint b;\r\n");

    auto targets = [&]() {
        std::vector<newui::text::TextStyleRange> found;
        for (const auto& range : editor.textControl()->styledRanges()) {
            if (range.style == CodeToolsVsix::kTargetStyleName) found.push_back(range);
        }
        return found;
    };

    const wchar_t span[] = L"2:4";
    EditorCommandArgs args{ span, 3, nullptr, 0, 0 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::HighlightLines, 0, &args));
    ASSERT_EQ(targets().size(), 1u);
    EXPECT_EQ(targets()[0].start, 8u) << "the start of line 2";
    EXPECT_EQ(targets()[0].length, std::wstring(L"template <class T>\r\nstruct Box {\r\n};").size()) << "to the end of line 4, without its break";

    const wchar_t past[] = L"9:10";
    EditorCommandArgs beyond{ past, 4, nullptr, 0, 0 };
    EXPECT_FALSE(editor.execCommand(EditorCommand::HighlightLines, 0, &beyond));

    editor.textControl()->model().insert(0, u"x");
    EXPECT_TRUE(targets().empty()) << "an edit moves the lines, so the tint goes";
}

TEST(CppEditorFind, HighlightSpanTintsExactlyTheTextItIsGiven)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"int a;\r\n  demo::Box<int, 2> x = demo::twice(3);\r\nint b;\r\n");

    auto target = [&]() {
        std::vector<newui::text::TextStyleRange> found;
        for (const auto& range : editor.textControl()->styledRanges()) {
            if (range.style == CodeToolsVsix::kTargetSpanStyleName) found.push_back(range);
        }
        return found;
    };

    const wchar_t box[] = L"2:3:2:20";   // `demo::Box<int, 2>`: columns 3 up to, not including, 20
    EditorCommandArgs args{ box, 8, nullptr, 0, 0 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::HighlightSpan, 0, &args));
    ASSERT_EQ(target().size(), 1u);
    EXPECT_EQ(target()[0].start, 10u) << "line 1 is 8 characters, plus two spaces";
    EXPECT_EQ(target()[0].length, std::wstring(L"demo::Box<int, 2>").size());

    const wchar_t call[] = L"2:25:2:36";   // `demo::twice`
    EditorCommandArgs second{ call, 9, nullptr, 0, 0 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::HighlightSpan, 0, &second));
    ASSERT_EQ(target().size(), 1u) << "the new target replaces the old one";
    EXPECT_EQ(target()[0].length, std::wstring(L"demo::twice").size());

    const wchar_t across[] = L"1:5:3:4";   // from `a;` to the `b` of line 3, over the line breaks
    EditorCommandArgs wide{ across, 7, nullptr, 0, 0 };
    EXPECT_TRUE(editor.execCommand(EditorCommand::HighlightSpan, 0, &wide));
    ASSERT_EQ(target().size(), 1u);
    EXPECT_EQ(target()[0].start, 4u);

    const wchar_t nonsense[] = L"2:9:1:1";   // ends before it starts
    EditorCommandArgs bad{ nonsense, 7, nullptr, 0, 0 };
    EXPECT_FALSE(editor.execCommand(EditorCommand::HighlightSpan, 0, &bad));
}
TEST(CppEditorFind, GoToLineLeavesRoomAroundTheLineInsteadOfLandingOnTheEdgeOfThePage)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 400), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    std::wstring document;
    for (int i = 1; i <= 300; ++i) {
        document += L"line " + std::to_wstring(i) + L"\n";
    }
    editor.textControl()->setText(newui::fromWide(document));
    root->setBounds(newui::Rect(0, 0, 900, 401));   // re-runs the layout with the text in place
    (void)editor.textControl()->contentSize();      // builds the text layout (what a paint would)
    editor.scrollView()->updateLayout();
    newui::ScrollBar* bar = editor.scrollView()->vBar();
    ASSERT_TRUE(bar->isVisible());
    ASSERT_GT(bar->pageSize(), 0.0f);

    auto lineMiddle = [&]() {
        const newui::Rect caret = editor.textControl()->controller().caretDocumentRect();
        return caret.top() + caret.size().height * 0.5f;
    };

    // A far jump puts the line in the middle of the page, not on its edge.
    ASSERT_TRUE(editor.findReplace()->goToLine(L"150"));
    const newui::Rect caret = editor.textControl()->controller().caretDocumentRect();
    ASSERT_GT(caret.size().height, 0.0f);
    EXPECT_NEAR(lineMiddle(), bar->value() + bar->pageSize() * 0.5f, caret.size().height * 1.5f);

    // A line already comfortably in view leaves the page alone.
    const float before = bar->value();
    ASSERT_TRUE(editor.findReplace()->goToLine(L"152"));
    EXPECT_FLOAT_EQ(bar->value(), before);

    // A line right at the bottom edge is not comfortable: it is brought toward the middle.
    bar->setValue(lineMiddle() + caret.size().height - bar->pageSize());   // line 152's bottom now at the very edge
    ASSERT_TRUE(editor.findReplace()->goToLine(L"152"));
    EXPECT_NEAR(lineMiddle(), bar->value() + bar->pageSize() * 0.5f, caret.size().height * 1.5f);
}

TEST(CppEditorFind, RenameUsesLibclangToRenameTheDeclarationAndEveryRealReferenceToIt)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    ASSERT_NE(editor.findReplace(), nullptr);
    const std::wstring text = L"int count = 0;\nvoid f() { count = count + 1; }\n";
    editor.textControl()->setText(newui::fromWide(text));
    editor.textControl()->caret().setPosition(newui::text::TextPosition(text.find(L"count")));   // the declaration
    CodeToolsVsix::FindReplaceController* find = editor.findReplace();

    find->showReplace();   // seeds Find and Replace from the token under the caret
    find->setReplacement(L"total");

    EXPECT_EQ(find->renameCurrent(), 3u);
    EXPECT_EQ(editor.textControl()->text(), u"int total = 0;\nvoid f() { total = total + 1; }\n");
    EXPECT_TRUE(editor.textControl()->undo());   // one step
    EXPECT_EQ(editor.textControl()->text(), newui::fromWide(text));
}

TEST(CppEditorFind, CaretOnASymbolHighlightsEveryOtherRealReferenceToIt)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    const std::wstring text = L"int count = 0;\nvoid f() { count = count + 1; }\n";
    editor.textControl()->setText(newui::fromWide(text));   // no RunLoop in tests: HighlightController parses synchronously

    editor.textControl()->caret().setPosition(newui::text::TextPosition(text.find(L"count")));   // the declaration

    std::size_t occurrenceRanges = 0;
    for (const auto& range : editor.textControl()->styledRanges()) {
        if (range.style == CodeToolsVsix::kOccurrenceStyleName) {
            ++occurrenceRanges;
        }
    }
    EXPECT_EQ(occurrenceRanges, 3u);   // the declaration and both uses - semantic, not textual (see below)
}

TEST(CppEditorFind, OccurrenceHighlightIsSemanticNotJustSameSpelledText)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    // Two unrelated locals named "count" in different, non-overlapping scopes.
    const std::wstring text = L"void f() { int count = 1; count = 2; }\nvoid g() { int count = 3; }\n";
    editor.textControl()->setText(newui::fromWide(text));

    editor.textControl()->caret().setPosition(newui::text::TextPosition(text.find(L"count")));   // f's count

    std::size_t occurrenceRanges = 0;
    for (const auto& range : editor.textControl()->styledRanges()) {
        if (range.style == CodeToolsVsix::kOccurrenceStyleName) {
            ++occurrenceRanges;
        }
    }
    EXPECT_EQ(occurrenceRanges, 2u);   // f's declaration + assignment only, not g's unrelated "count"
}

TEST(CppEditorFind, DoubleClickWordSelectStillHighlightsOccurrencesDespiteTheCaretLandingPastTheWord)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    const std::wstring text = L"int count = 0;\nvoid f() { count = count + 1; }\n";
    editor.textControl()->setText(newui::fromWide(text));

    const std::size_t start = text.find(L"count");
    const std::size_t end = start + 5;   // wcslen(L"count")
    // Mirrors TextController::selectWordAt()'s own double-click sequence (controls.cpp): select
    // the word, then land the caret one past its last character - outside the identifier's own
    // spelling range, which findOccurrences() alone would reject.
    editor.textControl()->selection().setRange(newui::text::TextRange(start, end - start));
    editor.textControl()->caret().setPosition(newui::text::TextPosition(end));

    std::size_t occurrenceRanges = 0;
    for (const auto& range : editor.textControl()->styledRanges()) {
        if (range.style == CodeToolsVsix::kOccurrenceStyleName) {
            ++occurrenceRanges;
        }
    }
    EXPECT_EQ(occurrenceRanges, 3u);
}

TEST(CppEditorFind, MovingTheCaretOffARenamableSymbolClearsTheOccurrenceHighlight)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    const std::wstring text = L"int count = 0;\n";
    editor.textControl()->setText(newui::fromWide(text));

    editor.textControl()->caret().setPosition(newui::text::TextPosition(text.find(L"count")));
    const auto hasOccurrence = [&]() {
        const std::vector<newui::text::TextStyleRange> ranges = editor.textControl()->styledRanges();
        return std::any_of(ranges.begin(), ranges.end(),
            [](const newui::text::TextStyleRange& r) { return r.style == CodeToolsVsix::kOccurrenceStyleName; });
    };
    ASSERT_TRUE(hasOccurrence());

    editor.textControl()->caret().setPosition(newui::text::TextPosition(0));   // "i" of "int" - a keyword
    EXPECT_FALSE(hasOccurrence());
}

TEST(CppEditorFind, EditingCommandsStillActOnTheSourcePane)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppFindRoot");
    CodeToolsVsix::CppEditor editor(root);
    editor.textControl()->setText(u"x");
    editor.textControl()->model().insert(1, u"y");
    EXPECT_TRUE(editor.execCommand(EditorCommand::Undo, 0, nullptr));
    EXPECT_EQ(editor.textControl()->text(), u"x");
}

TEST(CppEditor, LinesTheCompilerSkipsAreTintedAndSayWhyOnTheFirst) {
    const std::wstring text = L"#define F 1\n#if F\nint on;\n#else\nint off;\n#endif\n#ifdef NEVER\nint a;\n\nint b;\n#endif\n";
    const auto ranges = CodeToolsVsix::inactiveRanges(text, "inactive_test.cpp", CodeToolsVsix::wideToUtf8(text), { "-std=c++17" });

    ASSERT_EQ(ranges.size(), 4u) << "int off; and the three lines under #ifdef NEVER (one empty)";
    const std::size_t offLine = text.find(L"int off;");
    EXPECT_EQ(ranges[0].start, offLine);
    EXPECT_EQ(ranges[0].length, 8u);
    for (const auto& range : ranges) EXPECT_EQ(range.style, std::string(CodeToolsVsix::kInactiveStyleName)) << "one tint for all";
    EXPECT_EQ(ranges[0].annotation, "inactive: depends on F") << "the #else is the other side of #if F";
    EXPECT_EQ(ranges[1].annotation, "inactive: depends on NEVER");
    EXPECT_TRUE(ranges[2].annotation.empty()) << "said once per region";
    EXPECT_EQ(ranges[2].length, 1u) << "an empty line still carries the tint";
}

TEST(CppEditor, TurningTheNotesOffKeepsTheTintAndDropsTheText) {
    const std::wstring text = L"#ifdef NEVER\nint a;\n#endif\n";
    const auto ranges = CodeToolsVsix::inactiveRanges(text, "inactive_notes.cpp", CodeToolsVsix::wideToUtf8(text), { "-std=c++17" }, false);

    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].style, std::string(CodeToolsVsix::kInactiveStyleName));
    EXPECT_TRUE(ranges[0].annotation.empty());
}

TEST(CppEditor, InCommentOrStringFollowsTheEditsSinceTheColorsWereSet) {
    using CodeToolsVsix::CompletionController;
    newui::TextControl text;
    text.setText(u"int a; // note\nint b;");
    text.setStyleLayer(CodeToolsVsix::HighlightController::kColorsLayer, { { 0, 3, "keyword" }, { 7, 7, "comment" }, { 15, 3, "keyword" } });
    const auto in = [&text](std::size_t offset) {
        return CompletionController::inCommentOrString(text, offset);
    };
    EXPECT_FALSE(in(2));
    EXPECT_TRUE(in(9));
    EXPECT_TRUE(in(14)) << "just past its last character";
    EXPECT_FALSE(in(15)) << "the next line";

    text.model().insert(0, u"xy");   // no pass has run since
    EXPECT_FALSE(in(8));
    EXPECT_TRUE(in(9));
    EXPECT_TRUE(in(16));
    EXPECT_FALSE(in(17));
}

TEST(CppEditor, ProblemsAtFollowsTheTextTypedSinceTheyWereFound) {
    TestOwner owner;
    CodeToolsVsix::CppEditor editor(owner.make<newui::RootView>(nullptr, newui::Rect(0, 0, 600, 400), "problemsAtRoot"));
    editor.textControl()->setText(u"int a;\nmissing b;\n");
    editor.showLiveProblems("test", { { 2, 1, true, "undeclared" }, { 2, 9, false, "unused" } });
    EXPECT_EQ(editor.problemsAt(7), "undeclared");
    EXPECT_EQ(editor.problemsAt(15), "unused");

    editor.textControl()->model().insert(0, u"xyz");
    EXPECT_EQ(editor.problemsAt(9), "");
    EXPECT_EQ(editor.problemsAt(10), "undeclared");
    EXPECT_EQ(editor.problemsAt(16), "undeclared");
    EXPECT_EQ(editor.problemsAt(17), "");
    EXPECT_EQ(editor.problemsAt(18), "unused");
}

TEST(CppEditor, FreshFoldsKeepWhatWasCollapsed) {
    using newui::text::TextFold;
    const std::vector<TextFold> current = { { 40, 5, u"...", true }, { 10, 90, u"...", false }, { 20, 5, u"...", true }, { 70, 5, u"...", true } };
    std::vector<TextFold> folds = { { 10, 91, u"...", true }, { 20, 6, u"..." }, { 21, 3, u"..." }, { 40, 5, u"..." }, { 40, 2, u"..." } };

    CodeToolsVsix::keepCollapsed(folds, current);
    EXPECT_FALSE(folds[0].collapsed) << "open before, open now";
    EXPECT_TRUE(folds[1].collapsed) << "its length may change";
    EXPECT_FALSE(folds[2].collapsed);
    EXPECT_TRUE(folds[3].collapsed);
    EXPECT_TRUE(folds[4].collapsed) << "both that start there";

    CodeToolsVsix::keepCollapsed(folds, {});
    for (const TextFold& fold : folds) EXPECT_FALSE(fold.collapsed);
}

TEST(CppEditor, FadingSwitchesTheSkippedLinesToTheFadedStyleAndLeavesTheRest) {
    using newui::text::TextStyleRange;
    const std::vector<TextStyleRange> ranges = { { 0, 6, CodeToolsVsix::kInactiveStyleName }, { 7, 3, CodeToolsVsix::kProblemStyleName } };

    const auto faded = CodeToolsVsix::withInactiveLook(ranges, true);
    ASSERT_EQ(faded.size(), 2u);
    EXPECT_EQ(faded[0].style, std::string(CodeToolsVsix::kInactiveFadedStyleName));
    EXPECT_EQ(faded[1].style, std::string(CodeToolsVsix::kProblemStyleName));
    EXPECT_EQ(CodeToolsVsix::withInactiveLook(ranges, false)[0].style, std::string(CodeToolsVsix::kInactiveStyleName));
}

TEST(CppEditor, TheFadedStyleOverlaysTheThemeBackgroundAndThePlainOneDoesNot) {
    lex::Theme theme = lex::Theme::light();
    auto sheet = CodeToolsVsix::highlightStyleSheet(theme);
    const newui::TextStyle* plain = sheet->style(CodeToolsVsix::kInactiveStyleName);
    const newui::TextStyle* faded = sheet->style(CodeToolsVsix::kInactiveFadedStyleName);
    ASSERT_NE(plain, nullptr);
    ASSERT_NE(faded, nullptr);
    EXPECT_TRUE(plain->overlayColor().isNull());
    EXPECT_FALSE(faded->overlayColor().isNull());
    EXPECT_EQ(faded->overlayComposite(), newui::CompositeMode::SrcOver);
    EXPECT_FLOAT_EQ(faded->overlayColor().a, CodeToolsVsix::kDefaultFadeStrength / 100.0f);
    EXPECT_FLOAT_EQ(CodeToolsVsix::highlightStyleSheet(theme, 40)->style(CodeToolsVsix::kInactiveFadedStyleName)->overlayColor().a, 0.4f)
        << "the strength is the overlay's alpha";
    EXPECT_FLOAT_EQ(CodeToolsVsix::highlightStyleSheet(theme, 250)->style(CodeToolsVsix::kInactiveFadedStyleName)->overlayColor().a, 1.0f)
        << "clamped to 100";
    EXPECT_EQ(faded->lineBackgroundColor(), plain->lineBackgroundColor()) << "the same faint tint";
}

TEST(CppEditor, TheFontsShippedWithTheEditorGiveItsAnnotationAnItalicFace) {
    newui::Bundle::instance().loadFonts();
    BLFont italic;
    EXPECT_TRUE(newui::FontManager::createFont("Cascadia Mono Italic", 14.0f, italic));
    BLFont boldItalic;
    EXPECT_TRUE(newui::FontManager::createFont("Cascadia Mono Bold Italic", 14.0f, boldItalic));
    newui::Font family("Cascadia Mono", 14.0f);
    family.setItalic(true);
    ASSERT_NE(family.blFont(), nullptr) << "what the editor's annotation asks for";
    EXPECT_EQ(family.blFont()->face().style(), BL_FONT_STYLE_ITALIC) << "a real italic face, not the upright one";
    newui::Font upright("Cascadia Mono", 14.0f);
    ASSERT_NE(upright.blFont(), nullptr);
    EXPECT_NE(upright.blFont()->face().style(), BL_FONT_STYLE_ITALIC);
}

TEST(CppEditor, TheEditorsDirectWriteTextCanUseTheFontsShippedWithIt) {
    newui::Bundle::instance().loadFonts();
    const newui::SystemFontInfo* shipped = nullptr;
    for (const newui::SystemFontInfo& info : newui::FontManager::listFonts()) {
        if (info.bundled) {
            shipped = &info;
            break;
        }
    }
    ASSERT_NE(shipped, nullptr) << "Resources/Fonts has fonts in it";
    BLFontFace face;
    ASSERT_EQ(face.create_from_file(shipped->filePath.c_str()), BL_SUCCESS);

    IDWriteFontCollection* collection = newui::text::DirectWriteResources::fontCollection();
    ASSERT_NE(collection, nullptr);
    UINT32 index = 0;
    BOOL exists = FALSE;
    ASSERT_TRUE(SUCCEEDED(collection->FindFamilyName(newui::utf8ToWide(face.family_name().data()).c_str(), &index, &exists)));
    EXPECT_TRUE(exists) << face.family_name().data();
}

// An editor that is already open takes the new theme's colors when the host's theme changes, not only on its next open.
TEST(CppEditor, AnOpenEditorFollowsAThemeChange)
{
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppThemeRoot");
    CodeToolsVsix::CppEditor editor(root);

    const auto rgb = [](newui::View& view) { return view.style().backgroundFill().color().toBLRgba32().value & 0xFFFFFFu; };
    auto* statusRow = root->findView("cppEditorStatusRow");
    ASSERT_NE(statusRow, nullptr);

    newui::UIColorManager::setColorOverride(newui::UIColorRole::WindowBackground, newui::Color(0x112233u, false));
    newui::UIColorManager::setColorOverride(newui::UIColorRole::ControlBackground, newui::Color(0x445566u, false));
    newui::UIColorManager::setColorOverride(newui::UIColorRole::HighlightBackground, newui::Color(0x778899u, false));
    CodeToolsVsix::ThemeEvents::instance().onChanged(CodeToolsVsix::ThemeEvents::instance());

    EXPECT_EQ(rgb(*root), 0x112233u);
    EXPECT_EQ(rgb(*statusRow), 0x778899u);

    for (auto role : { newui::UIColorRole::WindowBackground, newui::UIColorRole::ControlBackground, newui::UIColorRole::HighlightBackground }) {
        newui::UIColorManager::setColorOverride(role, std::nullopt);
    }
}

// CCE-10: a real multi-MB header through the whole editor. Run with --gtest_also_run_disabled_tests to see the
// numbers. With no run loop both highlight passes run inline, so the analyzers are also timed alone to split
// worker cost from UI-thread cost.
TEST(CppEditor, DISABLED_TimingsOnALargeRealHeader)
{
    const std::filesystem::path header = L"C:/Program Files (x86)/Windows Kits/10/Include/10.0.22621.0/um/MsHTML.h";
    if (!std::filesystem::exists(header)) {
        GTEST_SKIP() << "no " << header.string();
    }
    using clock = std::chrono::steady_clock;
    auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppTimingRoot");
    CodeToolsVsix::CppEditor editor(root);
    newui::TextFoldingControl& control = *editor.textControl();

    auto t0 = clock::now();
    ASSERT_TRUE(editor.load(header.wstring().c_str(), header.wstring().size()));
    auto t1 = clock::now();
    const std::wstring text = newui::toWideString(control.text());
    std::printf("%zu chars, %zu lines, %zu color runs, %zu folds\n", text.size(),
        static_cast<std::size_t>(std::count(text.begin(), text.end(), L'\n')), control.styledRanges().size(), control.folds().size());
    std::printf("load (read + both passes inline): %.0f ms\n", ms(t0, t1));

    t0 = clock::now();
    HighlightResult colors = analyzeCpp(text);
    t1 = clock::now();
    std::printf("worker: analyzeCpp %.0f ms (%zu ranges)\n", ms(t0, t1), colors.ranges.size());
    auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    t0 = clock::now();
    CodeToolsVsix::HighlightOverlay overlay = CodeToolsVsix::analyzeCppDiagnostics(text, document);
    t1 = clock::now();
    std::printf("worker: analyzeCppDiagnostics %.0f ms (%zu ranges)\n", ms(t0, t1), overlay.ranges.size());

    auto paint = [&root] {
        BLImage image(900, 700, BL_FORMAT_PRGB32);
        BLContext ctx(image);
        ctx.clear_all();
        root->paintChildren(ctx);
        ctx.end();
    };
    root->updateLayout();
    t0 = clock::now();
    paint();
    t1 = clock::now();
    std::printf("paint at the top: %.1f ms\n", ms(t0, t1));
    {
        // Paint split into its steps.
        BLImage image(900, 700, BL_FORMAT_PRGB32);
        BLContext ctx(image);
        newui::TextController& tc = control.controller();
        auto step = [&](const char* name, auto&& fn) {
            auto a = clock::now();
            fn();
            std::printf("  %-26s %8.1f ms\n", name, ms(a, clock::now()));
        };
        step("ensureLayoutUpToDate", [&] { tc.ensureLayoutUpToDate(); });
        step("caretDocumentRect", [&] { (void)tc.caretDocumentRect(); });
        step("drawCurrentLineHighlight", [&] { tc.drawCurrentLineHighlight(ctx); });
        step("drawLineBackgrounds", [&] { tc.drawLineBackgrounds(ctx, 800, 650); });
        step("drawDecorations bg", [&] { tc.drawDecorations(ctx, true); });
        step("drawInlayBackgrounds", [&] { tc.drawInlayBackgrounds(ctx, 650); });
        step("drawSelection", [&] { tc.drawSelection(ctx); });
        step("render", [&] { newui::text::TextRenderer r; r.render(ctx, 800, 650, tc.layoutEngine(), tc.textColor(), tc.scrollOffsetY(), tc.colorRuns()); });
        step("drawDecorations fg", [&] { tc.drawDecorations(ctx, false); });
        step("drawLineAnnotations", [&] { tc.drawLineAnnotations(ctx, 800, 650); });
        step("drawWhitespace", [&] { tc.drawWhitespace(ctx, 650); });
        step("drawCaret", [&] { tc.drawCaret(ctx); });
        step("TextControl::paint (all)", [&] { control.paint(ctx); });
        step("root paintChildren", [&] { root->paintChildren(ctx); });
        ctx.end();
    }

    newui::ScrollBar* bar = editor.scrollView()->vBar();
    t0 = clock::now();
    bar->setValue(editor.textControl()->contentSize().height / 2);
    paint();
    t1 = clock::now();
    std::printf("scroll to the middle + paint: %.1f ms\n", ms(t0, t1));
    t0 = clock::now();
    bar->setValue(bar->value() + 20.0f);
    paint();
    t1 = clock::now();
    std::printf("scroll one line + paint: %.1f ms\n", ms(t0, t1));

    const std::size_t middle = text.find(L"\n", text.size() / 2) + 1;
    t0 = clock::now();
    control.selection().clear();
    control.caret().setPosition(newui::text::TextPosition(middle));
    t1 = clock::now();
    std::printf("caret move (occurrences + republish): %.1f ms\n", ms(t0, t1));
    {
        auto step = [&](const char* name, auto&& fn) {
            auto a = clock::now();
            fn();
            std::printf("  %-26s %8.1f ms\n", name, ms(a, clock::now()));
        };
        std::wstring copy;
        std::string utf8;
        step("text()", [&] { copy = newui::toWideString(control.text()); });
        step("wideToUtf8(text)", [&] { utf8 = CodeToolsVsix::wideToUtf8(copy); });
        step("wideToUtf8(prefix)", [&] { (void)CodeToolsVsix::wideToUtf8(copy.substr(0, middle)); });
        const std::size_t byteOffset = CodeToolsVsix::wideToUtf8(copy.substr(0, middle)).size();
        std::size_t found = 0;
        step("findOccurrences", [&] { found = document->session().findOccurrences(byteOffset).size(); });
        std::printf("  (%zu occurrences)\n", found);
        using HC = CodeToolsVsix::HighlightController;
        const std::vector<newui::text::TextStyleRange> occurrences = control.styleLayer(HC::kOccurrenceLayer);
        step("occurrence layer (same)", [&] { control.setStyleLayer(HC::kOccurrenceLayer, occurrences); });
        std::vector<newui::text::TextStyleRange> colorRanges = colors.ranges;
        newui::text::ExpandedStyleLayer prepared;
        step("  worker: expandStyleLayer", [&] { prepared = newui::text::expandStyleLayer(*control.styleSheet(), colorRanges, false); });
        step("colors layer (prepared)", [&] {
            control.setStyleLayer(HC::kColorsLayer, std::move(colorRanges), std::move(prepared), control.styleSheet());
        });
        const std::vector<newui::text::TextStyleRange> overlayRanges = control.styleLayer(HC::kOverlayLayer);
        step("overlay layer (unprepared)", [&] { control.setStyleLayer(HC::kOverlayLayer, overlayRanges); });
        step("  ensureLayoutUpToDate", [&] { control.controller().ensureLayoutUpToDate(); });
    }

    t0 = clock::now();
    control.model().insert(middle, u"x");
    t1 = clock::now();
    paint();
    auto t2 = clock::now();
    std::printf("keystroke incl. both passes inline: %.0f ms, then paint %.1f ms\n", ms(t0, t1), ms(t1, t2));
}

// --meanings-file=<a C++ file>, in a Release build: what the names' meanings cost in the parser's pass, and applying them.
TEST(CppEditorMeanings, DISABLED_Timings)
{
    std::string path;
    if (!testargs::find("meanings-file", path)) {
        GTEST_SKIP() << "no --meanings-file";
    }
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point from) { return std::chrono::duration<double, std::milli>(clock::now() - from).count(); };
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    const std::string utf8((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::wstring text = newui::utf8ToWide(utf8);
    std::string build;   // --meanings-build=<the folder of its compile_commands.json>
    if (testargs::find("meanings-build", build)) {
        cpptools::setProjectCompileDatabase(std::filesystem::u8path(path).root_path().string(), build);
    }
    const auto document = std::make_shared<CodeToolsVsix::CppDocument>();
    document->setPath(path);
    const std::vector<std::string> flags = document->flags().args;
    clock::time_point from = clock::now();
    document->session().update(path, utf8, flags);
    std::printf("%zu characters, %zu lines; first parse %.0f ms\n", text.size(), static_cast<std::size_t>(std::count(text.begin(), text.end(), L'\n')), ms(from));
    const std::size_t middle = text.find(L'\n', text.size() / 2) + 1;
    std::size_t screen = middle;
    for (int i = 0; i < 60 && screen < text.size(); ++i) {
        screen = text.find(L'\n', screen) + 1;
    }
    for (int run = 0; run < 4; ++run) {
        from = clock::now();
        document->session().update(path, utf8, flags);
        const double parse = ms(from);
        std::vector<CodeToolsVsix::HighlightDocument::Colors> given;
        CodeToolsVsix::OverlayAsk ask;
        ask.visibleFrom = middle;
        ask.visibleTo = screen;
        ask.stale = []() { return false; };
        double first = 0.0;
        from = clock::now();
        ask.give = [&](CodeToolsVsix::HighlightDocument::Colors colors) {
            first = given.empty() ? ms(from) : first;
            given.push_back(std::move(colors));
        };
        CodeToolsVsix::analyzeCppDiagnostics(text, document, {}, ask);
        const double with = ms(from);
        from = clock::now();
        CodeToolsVsix::analyzeCppDiagnostics(text, document, {}, {});
        const double without = ms(from);

        TestOwner owner;
        auto* control = owner.make<newui::TextFoldingControl>();
        control->setText(newui::utf8ToUtf16(utf8));
        control->setTokenStyles(std::vector<std::string>(480, "keyword"), newui::TextControl::kParserTokens);
        std::size_t names = 0;
        double apply = 0.0;
        double longest = 0.0;
        for (CodeToolsVsix::HighlightDocument::Colors& stretch : given) {
            names += stretch.tokens.all().size();
            from = clock::now();
            control->setTokens(stretch.from, stretch.to, std::move(stretch.tokens), newui::TextControl::kParserTokens);
            const double took = ms(from);
            apply += took;
            longest = took > longest ? took : longest;
        }
        std::printf("reparse %.0f ms; screen's meanings %.0f ms after the pass began; pass %.0f ms, %.0f without; %zu names in %zu stretches, applied in %.2f ms (longest %.2f)\n",
            parse, first, with, without, names, given.size(), apply, longest);
    }
}

// Without a run loop the parse runs inline, so its colors are there at once.
TEST(CppEditorMeanings, AreGivenDropWithAnEditAndGoWithTheOption)
{
    using CodeToolsVsix::EditorAppearance;
    using CodeToolsVsix::Settings;
    const std::vector<std::string> keys{ std::string(EditorAppearance::kKeyPrefix) + "cpp.dark.semanticField",
                                         std::string(EditorAppearance::kKeyPrefix) + "cpp.light.semanticField" };
    for (const std::string& key : keys) {
        Settings::instance().set(key, L"#112233");
    }
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "codetools_meanings.cpp";
    const std::string code = "struct S { int size; int twice() { return size * 2; } };\n";
    std::ofstream(file, std::ios::binary) << code;
    {
        auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "meaningsRoot");
        CodeToolsVsix::CppEditor editor(root);
        ASSERT_TRUE(editor.load(file.wstring().c_str(), file.wstring().size()));
        const newui::TextFoldingControl& control = *editor.textControl();
        constexpr std::size_t set = newui::TextControl::kParserTokens;
        const std::size_t use = code.find("size *");
        EXPECT_NE(control.tokenStyleAt(use, set), "");
        EXPECT_EQ(control.tokenStyleAt(code.find("twice"), set), "") << "no color set for methods";

        Settings::instance().set(Settings::kSemanticHighlighting.key, L"false");
        EXPECT_TRUE(control.tokens(set).all().empty());
        Settings::instance().reset(Settings::kSemanticHighlighting.key);
        ASSERT_TRUE(editor.load(file.wstring().c_str(), file.wstring().size()));   // (no loop here to run the parse again on)
        EXPECT_NE(editor.textControl()->tokenStyleAt(use, set), "") << "on again";
    }
    for (const std::string& key : keys) {
        Settings::instance().reset(key);
    }
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
}

TEST(HighlightController, MeaningsForAnOlderTextAreNotShown)
{
    newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
    newui::RunLoop& loop = *loopThread.loop;
    loop.waitForStart();
    std::optional<TestOwner> owner;
    newui::TextFoldingControl* control = nullptr;
    std::unique_ptr<HighlightController> highlight;
    std::atomic<int> given{ 0 };
    std::atomic<bool> sawStale{ false };
    onLoop(loop, [&]() {
        owner.emplace();
        control = owner->make<newui::TextFoldingControl>();
        highlight = std::make_unique<HighlightController>(*control, &analyzeCpp);
        highlight->setDelay(std::chrono::milliseconds(5));
        highlight->setStagedOverlayAnalyzer([&](const std::wstring& text, const CodeToolsVsix::OverlayAsk& ask) {
            const auto give = [&](std::uint16_t kind) {
                CodeToolsVsix::HighlightDocument::Colors colors;
                colors.from = 0;
                colors.to = text.size();
                colors.tokens.append({ 0, 3, kind });
                ask.give(std::move(colors));
                ++given;
            };
            give(1);
            for (int i = 0; i < 100 && !ask.stale() && text.size() < 8; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (text.size() < 8) {
                sawStale = ask.stale();
                give(2);   // too late
            }
            return CodeToolsVsix::HighlightOverlay();
        }, std::chrono::milliseconds(5));
        control->setText(u"one\n");
    });
    const auto shown = [&]() {
        std::vector<newui::text::TextToken> tokens;
        onLoop(loop, [&]() { tokens = control->tokens(newui::TextControl::kParserTokens).all(); });
        return tokens;
    };
    for (int i = 0; i < 200 && shown().empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(shown().size(), 1u) << "before the pass has ended";
    onLoop(loop, [&]() { control->model().insert(1, u"xx more"); });
    EXPECT_TRUE(shown().empty()) << "another word now";
    for (int i = 0; i < 200 && (given.load() < 3 || shown().empty()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(sawStale.load());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ASSERT_EQ(shown().size(), 1u);
    EXPECT_EQ(shown().front().kind, 1u) << "the new text's, not the late ones";
    onLoop(loop, [&]() { highlight.reset(); owner.reset(); });
    loop.quit();
    loopThread.thread.join();
}
