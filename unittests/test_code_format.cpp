// clang-format in the editor (CodeFormat, CppEditor::formatNow) and libclang's fix-its (cppProblems()).

#include "../extension/NativeEditControls/CodeFormat.h"
#include "../extension/NativeEditControls/CppDiagnostics.h"
#include "../extension/NativeEditControls/CppEditor.h"

#include "test_args.h"

#include <cpptools_codegen/formatting.h>

#include <newui/rootview.h>
#include <newui/runloop.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>

using namespace CodeToolsVsix;

namespace {

namespace fs = std::filesystem;

// A folder with a .clang-format of its own, which every file in it uses.
class Styled {
public:
    explicit Styled(const std::string& style = "BasedOnStyle: LLVM\nIndentWidth: 3\n") {
        root_ = fs::temp_directory_path() / ("codetools_format_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(root_ / "sub");
        if (!style.empty()) {
            std::ofstream(root_ / ".clang-format", std::ios::binary) << style;
        }
    }
    ~Styled() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    FormatAsk ask(const char* name = "a.cpp") const {
        FormatAsk ask;
        ask.path = (root_ / "sub" / name).wstring();
        return ask;
    }

private:
    fs::path root_;
};

std::wstring applied(std::wstring text, const std::vector<TextEdit>& edits) {
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        text.replace(it->offset, it->length, it->text);
    }
    return text;
}

// The text as formatted, or why not.
std::wstring formatted(const std::wstring& text, const FormatAsk& ask) {
    const FormatPlan plan = planFormat(text, ask);
    return plan.ok ? applied(text, plan.edits) : L"not formatted: " + std::wstring(plan.message.begin(), plan.message.end());
}

}  // namespace

TEST(CodeFormat, TheFilesAboveTheFileDecideTheStyle) {
    const Styled folder;
    EXPECT_EQ(formatted(L"int  f( ){\nreturn 1;}\n", folder.ask()), L"int f() { return 1; }\n");
    EXPECT_EQ(formatted(L"void f() {\n  a();\n  b();\n}\n", folder.ask()), L"void f() {\n   a();\n   b();\n}\n") << "3 spaces: the file's own style";
    EXPECT_TRUE(planFormat(L"int f();\n", folder.ask()).edits.empty()) << "formatted already";
}

TEST(CodeFormat, WithoutAStyleFileTheFallbackDecides) {
    const Styled folder("");
    FormatAsk ask = folder.ask();
    const FormatPlan none = planFormat(L"int  a;\n", ask);
    EXPECT_FALSE(none.ok);
    EXPECT_TRUE(none.noStyle);
    EXPECT_EQ(none.message, "No .clang-format for this file");
    for (const std::string& style : cpptools_codegen::fallbackStyles()) {
        ask.fallbackStyle = style;
        EXPECT_EQ(planFormat(L"int  a;\n", ask).ok, style != "none") << style;
    }
    ask.fallbackStyle = "Microsoft";
    EXPECT_EQ(formatted(L"void f() {\na();\nb();\n}\n", ask), L"void f()\n{\n    a();\n    b();\n}\n");
}

TEST(CodeFormat, ABrokenStyleFileIsSaidWithItsLine) {
    const Styled folder("BasedOnStyle: LLVM\nIndentWidht: 3\n");
    FormatAsk ask = folder.ask();
    ask.fallbackStyle = "LLVM";
    const FormatPlan plan = planFormat(L"int  a;\n", ask);
    EXPECT_FALSE(plan.ok);
    EXPECT_FALSE(plan.noStyle);
    EXPECT_NE(plan.message.find(".clang-format:2: "), std::string::npos) << plan.message;
    EXPECT_NE(plan.message.find("IndentWidht"), std::string::npos) << plan.message;
    EXPECT_NE(planFormat(L"int  a;\n", Styled("DisableFormat: true\n").ask()).message.find("off for this file"), std::string::npos);
}

TEST(CodeFormat, TheLanguagesAreClangFormats) {
    for (const wchar_t* name : {L"a.c", L"a.h", L"a.cpp", L"a.HPP", L"a.cc", L"a.inl", L"a.m", L"a.mm", L"a.json", L"a.proto", L"a.js", L"a.ts", L"a.cs", L"a.java"}) {
        EXPECT_EQ(formatUnavailable(std::wstring(L"C:\\x\\") + name), "") << fs::path(name).string();
    }
    EXPECT_EQ(formatUnavailable(L"C:\\x\\a.bob"), "bob files aren't formatted");
    EXPECT_EQ(formatUnavailable(L"C:\\x\\CMakeLists.txt"), "CMake files aren't formatted");
    for (const wchar_t* name : {L"a.txt", L"a.md", L"a.newui", L"a.json5", L"a", L"a.py", L"a.d\\b"}) {
        EXPECT_NE(formatUnavailable(std::wstring(L"C:\\x\\") + name), "") << fs::path(name).string();
    }
}

TEST(CodeFormat, OnlyTheAskedLinesChange) {
    const Styled folder;
    FormatAsk ask = folder.ask();
    ask.lines = {{1, 1}};
    EXPECT_EQ(formatted(L"int  a;\nint  b;\nint  c;\n", ask), L"int  a;\nint b;\nint  c;\n");
    ask = folder.ask("a.json");
    EXPECT_EQ(formatted(L"{\"a\":1,\n\"b\":[1,2]}\n", ask), L"{\n   \"a\": 1,\n   \"b\": [\n      1,\n      2\n   ]\n}\n") << "JSON, which clang-format takes as x = ...";
    ask.lines = {{1, 1}};
    EXPECT_EQ(formatted(L"{\n\"a\":1,\n\"b\":2\n}\n", ask), L"{\n   \"a\": 1,\n\"b\":2\n}\n") << "though JSON is worked out whole";
    ask.lines = {{7, 9}};
    EXPECT_FALSE(planFormat(L"{}\n", ask).ok) << "no such lines";
}

TEST(CodeFormat, OffsetsAreUtf16AndLineEndsStay) {
    const Styled folder;
    const std::wstring wide = std::wstring(1, wchar_t(0x00E9)) + std::wstring(1, wchar_t(0xD83D)) + std::wstring(1, wchar_t(0xDE00));
    EXPECT_EQ(formatted(L"// " + wide + L"\r\nint  a; // " + wide + L"\r\nint  b;\r\n", folder.ask()),
              L"// " + wide + L"\r\nint a; // " + wide + L"\r\nint b;\r\n");
}

TEST(CodeFormat, AnOffsetStaysOnItsCode) {
    const Styled folder;
    const std::wstring text = L"#include \"b.h\"\n#include \"a.h\"\n\nvoid  f(  ){\nif(x){\nrun(1,2);}\n}\n";
    const FormatPlan plan = planFormat(text, folder.ask());
    const std::wstring after = applied(text, plan.edits);
    ASSERT_TRUE(plan.ok);
    for (const wchar_t* code : {L"f(", L"if", L"x)", L"run", L"2)", L"b.h", L"a.h", L"void"}) {
        const std::size_t at = mapThroughEdits(text, plan.edits, text.find(code));
        EXPECT_EQ(after.compare(at, std::wcslen(code), code), 0) << fs::path(code).string() << " is at " << at;
    }
    EXPECT_EQ(mapThroughEdits(text, plan.edits, 0), 0u) << "the top stays the top";
    EXPECT_EQ(mapThroughEdits(text, plan.edits, text.size()), after.size());
    // Inside spaces that shrink: before the code that follows them.
    const std::vector<TextEdit> shrunk{{3, 4, L" "}};
    EXPECT_EQ(mapThroughEdits(L"int    a;", shrunk, 3), 3u);
    EXPECT_EQ(mapThroughEdits(L"int    a;", shrunk, 5), 3u);
    EXPECT_EQ(mapThroughEdits(L"int    a;", shrunk, 7), 4u);
}

TEST(CodeFormat, JoinedEditsMakeTheSameText) {
    std::wstring text;
    std::vector<TextEdit> edits;
    for (std::size_t i = 0; i < 100; ++i) {
        edits.push_back({text.size() + 3, i % 3, i % 2 == 0 ? L" " : L""});
        text += L"int" + std::wstring(i % 3, L' ') + std::wstring(1 + i % 7, L'x') + L";\n";
    }
    for (const std::size_t most : {std::size_t(1), std::size_t(2), std::size_t(17), std::size_t(99), std::size_t(100)}) {
        const std::vector<TextEdit> joined = joinEdits(text, edits, most);
        EXPECT_EQ(joined.size(), most);
        EXPECT_EQ(applied(text, joined), applied(text, edits)) << most;
    }
}

namespace {

std::vector<CppProblem> problemsIn(const std::wstring& text) {
    DiagnosticFilter filter;
    filter.syntaxOnly = false;
    const HighlightOverlay overlay = analyzeCppDiagnostics(text, std::make_shared<CppDocument>(), filter);
    const auto* analysis = std::any_cast<CppAnalysis>(&overlay.extra);
    return analysis != nullptr ? analysis->problems : std::vector<CppProblem>();
}

// A document open in an editor, in a folder with a style.
class Opened {
public:
    Opened(const Styled& folder, const std::string& text, const char* name = "a.cpp") : ask(folder.ask(name)), editor(root) {
        std::ofstream(fs::path(ask.path), std::ios::binary) << text;
        editor.load(ask.path.c_str(), ask.path.size());
    }
    std::u16string text() { return editor.textControl()->text(); }

private:
    newui::RootView* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "formatTestRoot");

public:
    FormatAsk ask;
    CppEditor editor;
};

}  // namespace

TEST(CodeFormat, AnEditorsTextIsFormattedAsOneUndoStepWithItsSelectionKept) {
    const Styled folder;
    const std::string messy = "void  f(  ){\nif(x){\nrun(1,2);}\n}\n";
    Opened file(folder, messy);
    const std::size_t run = messy.find("run");
    file.editor.textControl()->controller().setCursors({{run, run + 3}});
    const CppEditor::FormatReport report = file.editor.formatNow(file.ask);
    EXPECT_TRUE(report.ok);
    EXPECT_GT(report.changes, 1u);
    EXPECT_EQ(file.text(), u"void f() {\n   if (x) {\n      run(1, 2);\n   }\n}\n");
    const newui::text::TextCursor cursor = file.editor.textControl()->controller().cursors().front();
    EXPECT_EQ(file.text().substr(cursor.start(), cursor.end() - cursor.start()), u"run");
    EXPECT_TRUE(file.editor.execCommand(EditorCommand::Undo, 0, nullptr));
    EXPECT_EQ(file.text(), std::u16string(messy.begin(), messy.end())) << "one step";
    EXPECT_FALSE(file.editor.execCommand(EditorCommand::Undo, 0, nullptr));
}

TEST(CodeFormat, ManyChangesAreJoinedButMakeTheSameText) {
    const Styled folder;
    std::string messy, tidy;
    for (std::size_t i = 0; i < 1500; ++i) {
        messy += "int  a" + std::to_string(i) + "=1;\n";
        tidy += "int a" + std::to_string(i) + " = 1;\n";
    }
    Opened file(folder, messy);
    EXPECT_GT(file.editor.formatNow(file.ask).changes, 1500u);
    EXPECT_EQ(file.text(), std::u16string(tidy.begin(), tidy.end()));
}

TEST(CodeFormat, SelectedLinesLeaveOutTheOneTheSelectionOnlyReaches) {
    const Styled folder;
    Opened file(folder, "one\ntwo\nthree\n");
    newui::TextController& controller = file.editor.textControl()->controller();
    using Lines = std::vector<std::pair<std::size_t, std::size_t>>;
    controller.setCursors({{4, 4}});
    EXPECT_EQ(file.editor.selectedLines(), (Lines{{1, 1}}));
    controller.setCursors({{1, 8}});
    EXPECT_EQ(file.editor.selectedLines(), (Lines{{0, 1}}));
    controller.setCursors({{1, 9}});
    EXPECT_EQ(file.editor.selectedLines(), (Lines{{0, 2}}));
}

TEST(CodeFormat, TheLightBulbIsLeftOutWhereTheLineHasAnotherMark) {
    const Styled folder;
    Opened file(folder, "one\ntwo\nthree\n");
    const auto bulbs = [&file]() {
        std::size_t count = 0;
        for (const newui::GutterMark& mark : file.editor.textControl()->gutterMarks()) {
            count += mark.kind == newui::GutterMarkKind::Suggestion ? 1 : 0;
        }
        return count;
    };
    file.editor.setFixLines({2, 1});
    EXPECT_EQ(bulbs(), 2u);
    const std::wstring breakpoint = L"b:2";   // 1-based
    EditorCommandArgs args{breakpoint.c_str(), breakpoint.size()};
    ASSERT_TRUE(file.editor.execCommand(EditorCommand::SetGutterMarks, 0, &args));
    EXPECT_EQ(bulbs(), 1u) << "line 3's stays";
    EXPECT_EQ(file.editor.textControl()->gutterMarks().size(), 2u);
    file.editor.setFixLines({});
    EXPECT_EQ(bulbs(), 0u);
}

TEST(CppFixes, AMissingSemicolonHasItsPlaceInUtf16) {
    const std::wstring text = L"int f() {\n  /* " + std::wstring(1, wchar_t(0xD83D)) + std::wstring(1, wchar_t(0xDE00)) + L" */ int x = 1\n  return x;\n}\n";
    const std::vector<CppProblem> problems = problemsIn(text);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_TRUE(problems[0].isError);
    ASSERT_EQ(problems[0].fixes.size(), 1u);
    const CppFix& fix = problems[0].fixes[0];
    EXPECT_EQ(fix.line, 2u);
    EXPECT_EQ(fix.column, text.find(L"= 1") + 3 - text.find(L"  /*") + 1);
    EXPECT_EQ(fix.endColumn, fix.column);
    EXPECT_EQ(fix.replace, "");
    EXPECT_EQ(fix.with, ";");
    EXPECT_NE(fix.context.find("int x = 1"), std::string::npos);
    EXPECT_EQ(fix.context.find('\n'), std::string::npos);
}

TEST(CppFixes, AMisspelledMemberAndTheNotesOfAWarning) {
    const std::vector<CppProblem> member = problemsIn(L"struct Box { int length; int f(); };\nint Box::f() { return lenght; }\n");
    ASSERT_EQ(member.size(), 1u);
    EXPECT_NE(member[0].message.find("did you mean 'length'"), std::string::npos) << member[0].message;
    ASSERT_EQ(member[0].fixes.size(), 1u);
    EXPECT_EQ(member[0].fixes[0].replace, "lenght");
    EXPECT_EQ(member[0].fixes[0].with, "length");

    // Its two notes each suggest one: parentheses at two places, made together, or ==.
    const std::vector<CppProblem> assigned = problemsIn(L"int f(int a) {\n  if (a = 1) return 2;\n  return a;\n}\n");
    ASSERT_EQ(assigned.size(), 1u);
    EXPECT_FALSE(assigned[0].isError);
    EXPECT_EQ(assigned[0].option, "-Wparentheses");
    ASSERT_EQ(assigned[0].fixes.size(), 2u);
    EXPECT_EQ(assigned[0].fixes[0].replace, "a = 1");
    EXPECT_EQ(assigned[0].fixes[0].with, "(a = 1)");
    EXPECT_EQ(assigned[0].fixes[1].replace, "=");
    EXPECT_EQ(assigned[0].fixes[1].with, "==");
}

// --format-file=<a C++ file>, in a Release build: Shift+Alt+F on the UI thread, at the largest text it does there.
TEST(CodeFormat, DISABLED_TimesFormattingInline) {
    std::string path;
    if (!testargs::find("format-file", path)) {
        GTEST_SKIP() << "no --format-file";
    }
    std::ifstream in(fs::u8path(path), std::ios::binary);
    const std::string once((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ASSERT_FALSE(once.empty());
    for (const std::size_t size : { CppEditor::kFormatInline / 2, CppEditor::kFormatInline }) {
        std::string text;
        while (text.size() < size) {
            text += once;
        }
        text.resize(text.rfind('\n', size) + 1);
        const Styled folder;
        // On a run loop: without one the editor parses after each edit.
        newui::RunLoop::RunLoopThread loopThread = newui::RunLoop::runThreaded();
        newui::RunLoop& loop = *loopThread.loop;
        loop.waitForStart();
        for (int run = 0; run < 3; ++run) {
            std::promise<void> done;
            loop.post([&]() {
                Opened file(folder, text);
                const auto from = std::chrono::steady_clock::now();
                const CppEditor::FormatReport report = file.editor.formatNow(file.ask);
                std::printf("%zu characters: %.0f ms, %zu changes\n", text.size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(), report.changes);
                done.set_value();
            });
            done.get_future().wait();
        }
        loop.quit();
        loopThread.thread.join();
    }
}
