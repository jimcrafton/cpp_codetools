// What the editor makes of a file that is not C++: a CMakeLists.txt is colored and folded as CMake and never
// parsed by libclang; anything else is plain text. (A CMakeLists.txt opened as C++ filled with bogus
// "unknown type name" problems.)

#include "../extension/NativeEditControls/CppEditor.h"
#include "../extension/NativeEditControls/CppHighlight.h"

#include <newui/rootview.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

using CodeToolsVsix::CppEditor;
namespace fs = std::filesystem;

TEST(EditorFileKinds, TheNameDecidesWhetherAFileIsCppCMakeOrPlain) {
    EXPECT_EQ(CppEditor::fileKindFor(L"C:\\proj\\src\\main.cpp"), CppEditor::FileKind::Cpp);
    EXPECT_EQ(CppEditor::fileKindFor(L"C:/proj/include/Parser.H"), CppEditor::FileKind::Cpp);
    EXPECT_EQ(CppEditor::fileKindFor(L"a.inl"), CppEditor::FileKind::Cpp);
    EXPECT_EQ(CppEditor::fileKindFor(L"C:\\proj\\CMakeLists.txt"), CppEditor::FileKind::CMake);
    EXPECT_EQ(CppEditor::fileKindFor(L"cmakelists.TXT"), CppEditor::FileKind::CMake);
    EXPECT_EQ(CppEditor::fileKindFor(L"cmake/FindThing.cmake"), CppEditor::FileKind::CMake);
    EXPECT_EQ(CppEditor::fileKindFor(L"notes.txt"), CppEditor::FileKind::Plain);
    EXPECT_EQ(CppEditor::fileKindFor(L"README.md"), CppEditor::FileKind::Plain);
    EXPECT_EQ(CppEditor::fileKindFor(L"Makefile"), CppEditor::FileKind::Plain);
    EXPECT_EQ(CppEditor::fileKindFor(L""), CppEditor::FileKind::Plain);
    EXPECT_EQ(CppEditor::fileKindFor(L"D:\\bob\\tests\\setters.bob"), CppEditor::FileKind::Bob);
    EXPECT_EQ(CppEditor::fileKindFor(L"out/shapes.BOBI"), CppEditor::FileKind::Bob);
    EXPECT_EQ(CppEditor::fileKindFor(L"tools/checkViewOwnership.PY"), CppEditor::FileKind::Python);
    EXPECT_EQ(CppEditor::fileKindFor(L"start.pyw"), CppEditor::FileKind::Python);
    EXPECT_EQ(CppEditor::fileKindFor(L"cache.pyc"), CppEditor::FileKind::Plain);
    EXPECT_EQ(CppEditor::lineCommentFor(CppEditor::FileKind::Cpp), L"//");
    EXPECT_EQ(CppEditor::lineCommentFor(CppEditor::FileKind::Python), L"#");
    EXPECT_EQ(CppEditor::lineCommentFor(CppEditor::FileKind::CMake), L"#");
    EXPECT_EQ(CppEditor::lineCommentFor(CppEditor::FileKind::Bob), L"#");
    EXPECT_EQ(CppEditor::lineCommentFor(CppEditor::FileKind::Plain), L"");
}

TEST(EditorFileKinds, CMakeTextGetsColorsAndPlainTextGetsNone) {
    const std::wstring text = L"add_library(core STATIC a.cpp)  # the core\n";

    const auto cmake = CodeToolsVsix::analyzeCMake(text);
    EXPECT_FALSE(cmake.ranges.empty());
    EXPECT_TRUE(cmake.foldsValid);

    const auto plain = CodeToolsVsix::analyzePlainText(text);
    EXPECT_TRUE(plain.ranges.empty());
    EXPECT_TRUE(plain.folds.empty());
}

TEST(EditorFileKinds, PythonTextGetsColorsAndNoFolds) {
    const std::wstring text = L"def run(x):\n    return 42  # note\n";
    const auto result = CodeToolsVsix::analyzePython(text);
    EXPECT_FALSE(result.ranges.empty());
    EXPECT_TRUE(result.folds.empty());
}

TEST(EditorFileKinds, CMakeBlocksFoldWhatIsBetweenTheirCommands) {
    const std::wstring text =
        L"function(f)\n"          // line 0
        L"  if(A)\n"              // 1
        L"    set(x 1)\n"         // 2
        L"  elseif(B)\n"          // 3
        L"    set(x 2)\n"         // 4
        L"  else()\n"             // 5
        L"    set(x 3)\n"         // 6
        L"  endif()\n"            // 7
        L"endfunction()\n"        // 8
        L"set(one line)\n";
    auto folds = CodeToolsVsix::cmakeFoldsFor(text);
    std::sort(folds.begin(), folds.end(), [](const auto& a, const auto& b) { return a.start < b.start; });

    // the function body, and one fold per branch of the if
    ASSERT_EQ(folds.size(), 4u);
    std::size_t functionBody = std::wstring::npos;
    for (const auto& fold : folds) {
        if (fold.start == text.find(L"function(f)") + std::wstring(L"function(f)").size()) functionBody = fold.length;
    }
    EXPECT_NE(functionBody, std::wstring::npos) << "starts at the end of the function line";
    EXPECT_EQ(text.substr(folds[0].start + folds[0].length, 14), L"endfunction()\n");
}

TEST(EditorFileKinds, ABlockOnOneLineOrWithoutItsEndDoesNotFold) {
    EXPECT_TRUE(CodeToolsVsix::cmakeFoldsFor(L"if(A) set(x 1) endif()\n").empty());
    EXPECT_TRUE(CodeToolsVsix::cmakeFoldsFor(L"foreach(i a b)\n  set(x ${i})\n").empty()) << "never closed";
    EXPECT_TRUE(CodeToolsVsix::cmakeFoldsFor(L"").empty());
}

namespace {

struct TempFile
{
    fs::path path;
    TempFile(const std::string& name, const std::string& text) {
        static int counter = 0;
        path = fs::temp_directory_path() / ("editor_kind_" + std::to_string(++counter) + "_" +
               std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(path);
        path /= name;
        std::ofstream(path, std::ios::binary) << text;
    }
    ~TempFile() {
        std::error_code ec;
        fs::remove_all(path.parent_path(), ec);
    }
};

}  // namespace

TEST(EditorFileKinds, ACMakeFileLoadsWithoutBeingParsedAsCpp) {
    TempFile file("CMakeLists.txt",
        "add_executable(cppoutline main.cpp)\n\n"
        "target_link_libraries(cppoutline PRIVATE cpptools)\n"
        "cpptools_copy_libclang_dll(cppoutline)\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "fileKindRoot");
    CppEditor editor(root);
    ASSERT_NE(editor.textControl(), nullptr);

    const std::wstring path = file.path.wstring();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.fileKind(), CppEditor::FileKind::CMake);
    ASSERT_NE(editor.statusBar(), nullptr);
    EXPECT_TRUE(editor.statusBar()->problems().empty()) << "libclang must not have judged it";
}

TEST(EditorFileKinds, BobFoldsItsBlocksBlockCommentsAndRunsOfLineComments) {
    const std::wstring text =
        L"# one\n"                 // 0
        L"# two\n"                 // 1
        L"# three\n"               // 2
        L"class A {\n"             // 3
        L"    x: int32; # alone\n" // 4
        L"    #{ a\n"              // 5
        L"       b }#\n"           // 6
        L"    msg f { }\n"         // 7
        L"}\n"                     // 8
        L"# single\n";             // 9
    const auto result = CodeToolsVsix::analyzeBob(text);
    EXPECT_FALSE(result.ranges.empty());
    std::vector<std::wstring> folded;
    for (const auto& fold : result.folds) {
        folded.push_back(text.substr(fold.start, fold.length));
    }
    std::sort(folded.begin(), folded.end());
    std::vector<std::wstring> expected = {
        L"\n# two\n# three",
        L"\n    x: int32; # alone\n    #{ a\n       b }#\n    msg f { }\n",
        L" a\n       b ",
    };
    std::sort(expected.begin(), expected.end());
    EXPECT_EQ(folded, expected);
}

TEST(EditorFileKinds, ABobFileShowsTheBreadcrumbAndOthersDoNot) {
    TempFile bobFile("shapes.bob", "lib shapes\n{\n    class Rectangle { public { width: int32; } }\n}\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "bobKindRoot");
    CppEditor editor(root);
    ASSERT_NE(editor.breadcrumb(), nullptr);
    EXPECT_FALSE(editor.breadcrumb()->isVisible());
    const std::wstring path = bobFile.path.wstring();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    EXPECT_EQ(editor.fileKind(), CppEditor::FileKind::Bob);
    EXPECT_TRUE(editor.breadcrumb()->isVisible());
    EXPECT_TRUE(editor.statusBar()->problems().empty());

    TempFile cmakeFile("CMakeLists.txt", "project(x)\n");
    const std::wstring cmakePath = cmakeFile.path.wstring();
    ASSERT_TRUE(editor.load(cmakePath.c_str(), cmakePath.size()));
    EXPECT_FALSE(editor.breadcrumb()->isVisible());
    EXPECT_TRUE(editor.outline().empty());
}

TEST(EditorFileKinds, APlainTextFileHasNoProblems) {
    TempFile file("notes.txt", "int = ; this is not code\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "plainKindRoot");
    CppEditor editor(root);

    const std::wstring path = file.path.wstring();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.fileKind(), CppEditor::FileKind::Plain);
    EXPECT_TRUE(editor.statusBar()->problems().empty());
}

// Run by name (--gtest_also_run_disabled_tests): how long a splitter drag costs the editor per step. Prints to stdout.
TEST(EditorFileKinds, DISABLED_ResizingAnEditorHoldingARealFileIsCheap) {
    const fs::path repo = fs::path(EXPLORER_TEST_FIXTURES).parent_path().parent_path().parent_path();
    const std::wstring path = (repo / "3rdparty/newui/examples/controls1.cpp").wstring();
    ASSERT_TRUE(fs::exists(path)) << "needs the newui example (about 600 lines)";
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 1000, 700), "resizeBenchRoot");
    CppEditor editor(root);
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));
    root->setBounds(newui::Rect(0, 0, 1000, 700));

    const int steps = 80;
    double total = 0.0, worst = 0.0;
    for (int i = 0; i < steps; ++i) {
        const float width = 700.0f + float((i * 37) % 300);   // a drag back and forth
        const auto start = std::chrono::steady_clock::now();
        root->setBounds(newui::Rect(0, 0, width, 700));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        total += ms;
        worst = (std::max)(worst, ms);
    }
    std::printf("resize of a 600-line editor: %.2f ms per step on average, %.2f ms worst, over %d steps\n", total / steps, worst, steps);
}

TEST(EditorFileKinds, ACppFileIsStillAnalyzedAsCpp) {
    TempFile file("a.cpp", "int main() { return 0; }\n");
    auto* root = new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "cppKindRoot");
    CppEditor editor(root);

    const std::wstring path = file.path.wstring();
    ASSERT_TRUE(editor.load(path.c_str(), path.size()));

    EXPECT_EQ(editor.fileKind(), CppEditor::FileKind::Cpp);
}
