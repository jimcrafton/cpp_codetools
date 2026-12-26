// What a large file turns off in the editor (docs/large-files.md, "Large-file mode"), and what that saves.

#include "../extension/NativeEditControls/CppEditor.h"
#include "../extension/NativeEditControls/WorkspaceInfo.h"

#include <cpptools/projectindex.h>
#include <newui/rootview.h>

#include <gtest/gtest.h>

#include <Windows.h>
#include <psapi.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using CodeToolsVsix::CppEditor;
using CodeToolsVsix::HighlightController;
using CodeToolsVsix::Settings;
namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMegabyte = 1024 * 1024;

class LargeFiles : public testing::Test {
protected:
    LargeFiles() : folder_(fs::temp_directory_path() / ("editor_large_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(folder_);
        limits(1, 2);
    }
    ~LargeFiles() override {
        Settings::instance().reset(Settings::kLargeFileAnalysisMb.key);
        Settings::instance().reset(Settings::kLargeFileColorsMb.key);
        std::error_code ignored;
        fs::remove_all(folder_, ignored);
    }
    static void limits(int analysis, int colors) {
        Settings::instance().set(Settings::kLargeFileAnalysisMb.key, std::to_wstring(analysis));
        Settings::instance().set(Settings::kLargeFileColorsMb.key, std::to_wstring(colors));
    }
    // `size` characters of nothing, in few lines: many make every step slow.
    static std::string blank(std::size_t size) {
        std::string text(size, ' ');
        for (std::size_t i = 0; i < size; i += 1000) {
            text[i] = '\n';
        }
        return text;
    }
    // One function with a mistake and a comment, then nothing up to `size`.
    static std::string code(std::size_t size) {
        std::string text = "void f()\n{\n    return 1 +;\n}\n// end\n";
        return text + blank(size > text.size() ? size - text.size() : 0);
    }
    fs::path file(const std::string& name, const std::string& text) const {
        std::ofstream(folder_ / name, std::ios::binary) << text;
        return folder_ / name;
    }
    static bool load(CppEditor& editor, const fs::path& path) {
        return editor.load(path.wstring().c_str(), path.wstring().size());
    }
    static newui::RootView* root() { return new newui::RootView(nullptr, newui::Rect(0, 0, 900, 700), "largeRoot"); }
    static bool colored(const CppEditor& editor) { return !editor.textControl()->styleLayer(HighlightController::kColorsLayer).empty(); }

    fs::path folder_;
};

} // namespace

TEST_F(LargeFiles, EachLimitTurnsMoreOff) {
    CppEditor editor(root());
    ASSERT_TRUE(load(editor, file("small.cpp", code(100))));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::Full);
    EXPECT_FALSE(editor.statusBar()->problems().empty());
    EXPECT_EQ(editor.notice()->message(), "");

    ASSERT_TRUE(load(editor, file("large.cpp", code(kMegabyte + 1))));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::ColorsOnly);
    EXPECT_TRUE(colored(editor));
    EXPECT_FALSE(editor.textControl()->folds().empty());
    EXPECT_TRUE(editor.statusBar()->problems().empty()) << "the small file's are gone too";
    EXPECT_FALSE(editor.goToDefinition());
    EXPECT_FALSE(editor.completeAt(5));
    EXPECT_FALSE(editor.describeAt(5));
    EXPECT_EQ(editor.notice()->message(), "Large file. Turned off to keep the editor fast: errors, completion and Go to Definition.");

    ASSERT_TRUE(load(editor, file("huge.cpp", code(2 * kMegabyte + 1))));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::None);
    EXPECT_FALSE(colored(editor));
    EXPECT_TRUE(editor.textControl()->folds().empty());
    EXPECT_EQ(editor.notice()->message(),
              "Large file. Turned off to keep the editor fast: colors, folding, errors, completion and Go to Definition.");

    ASSERT_TRUE(load(editor, folder_ / "small.cpp"));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::Full);
    EXPECT_TRUE(colored(editor));
    EXPECT_EQ(editor.notice()->message(), "");
}

TEST_F(LargeFiles, TheNoticeNamesOnlyWhatTheLanguageHas) {
    CppEditor editor(root());
    ASSERT_TRUE(load(editor, file("a.cmake", "set(x 1)\n" + blank(kMegabyte))));
    EXPECT_EQ(editor.notice()->message(), "") << "nothing but a lexer looks at CMake";
    ASSERT_TRUE(load(editor, file("b.cmake", "set(x 1)\n" + blank(2 * kMegabyte))));
    EXPECT_EQ(editor.notice()->message(), "Large file. Turned off to keep the editor fast: colors, folding.");
    ASSERT_TRUE(load(editor, file("c.txt", blank(3 * kMegabyte))));
    EXPECT_EQ(editor.notice()->message(), "");
    ASSERT_TRUE(load(editor, file("d.bob", "lib a\n{\n}\n" + blank(2 * kMegabyte))));
    EXPECT_FALSE(editor.breadcrumb()->isVisible());
    EXPECT_TRUE(editor.outline().empty());
}

TEST_F(LargeFiles, TurningItOnLastsUntilAnotherFile) {
    CppEditor editor(root());
    const fs::path huge = file("huge.cpp", code(2 * kMegabyte + 1));
    ASSERT_TRUE(load(editor, huge));
    editor.analyzeAnyway();
    EXPECT_TRUE(editor.analyzes());
    EXPECT_TRUE(colored(editor));
    EXPECT_FALSE(editor.statusBar()->problems().empty());
    EXPECT_EQ(editor.notice()->message(), "");
    ASSERT_TRUE(load(editor, huge));
    EXPECT_TRUE(editor.analyzes()) << "a reload";
    ASSERT_TRUE(load(editor, file("other.cpp", code(2 * kMegabyte + 1))));
    EXPECT_FALSE(editor.analyzes());
}

TEST_F(LargeFiles, AFileThatGrowsPastALimitIsCutDownAndStaysSo) {
    CppEditor editor(root());
    const fs::path path = file("grows.cpp", code(100));
    const std::string indexed = cpptools::ProjectIndex::normalizePath(path.generic_u8string());
    ASSERT_TRUE(load(editor, path));
    ASSERT_TRUE(editor.replaceDocumentText(0, 0, L"int a;\n"));
    editor.textControl()->model().insert(0, u"int b;\n");
    EXPECT_NE(CodeToolsVsix::WorkspaceInfo::instance().unsavedText(indexed), nullptr);

    ASSERT_TRUE(editor.replaceDocumentText(0, 0, std::wstring(2 * kMegabyte, L' ')));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::None);
    EXPECT_FALSE(colored(editor));
    EXPECT_TRUE(editor.textControl()->folds().empty());
    EXPECT_TRUE(editor.statusBar()->problems().empty());
    EXPECT_EQ(CodeToolsVsix::WorkspaceInfo::instance().unsavedText(indexed), nullptr) << "not parsed for the index either";
    EXPECT_NE(editor.notice()->message(), "");

    ASSERT_TRUE(editor.textControl()->undo());
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::None) << "back below the limit: not flipped again while typing";
    ASSERT_TRUE(load(editor, path));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::Full);
}

TEST_F(LargeFiles, ALimitAppliesToOpenFiles) {
    CppEditor editor(root());
    ASSERT_TRUE(load(editor, file("a.cpp", code(kMegabyte + 1))));
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::ColorsOnly);
    limits(0, 0);
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::Full);
    limits(0, 1);
    EXPECT_EQ(editor.analysis(), CppEditor::Analysis::None);
}

TEST_F(LargeFiles, ALanguagesNoticeGoesFirst) {
    CppEditor editor(root());
    ASSERT_TRUE(load(editor, file("a.cpp", code(kMegabyte + 1))));
    const std::string large = editor.notice()->message();
    editor.setNotice("stopped", "Try again");
    EXPECT_EQ(editor.notice()->message(), "stopped");
    editor.setNotice("", "");
    EXPECT_EQ(editor.notice()->message(), large);
}

// Not a test: what opening costs with everything, colors only, and neither. Run one at a time, each in its own process, as
// memory is the process's: --gtest_also_run_disabled_tests --gtest_filter=*DISABLED_Opening/10MB_Full
class LargeFileCosts : public LargeFiles, public testing::WithParamInterface<std::tuple<int, int>> {};

TEST_P(LargeFileCosts, DISABLED_Opening) {
    const auto [megabytes, level] = GetParam();
    limits(level == 0 ? 0 : 1, level == 2 ? 1 : 0);
    std::string text = "#include <string>\n#include <vector>\n";
    for (std::size_t i = 0; text.size() < megabytes * kMegabyte; ++i) {
        const std::string n = std::to_string(i);
        text += "// Item " + n + " of the generated file.\nclass Item" + n + " {\npublic:\n    explicit Item" + n + "(int value) : value_(value) {}\n"
                "    int value() const { return value_ * " + n + "; }\n    void add(const std::vector<int>& more) {\n"
                "        for (int each : more) {\n            value_ += each;\n        }\n    }\n\nprivate:\n    int value_ = 0;\n"
                "    std::string name_ = \"item\";\n};\n\n";
    }
    const fs::path path = file("cost.cpp", text);
    text = std::string();
    const auto privateMb = []() {
        PROCESS_MEMORY_COUNTERS_EX use{};
        ::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&use), sizeof(use));
        return static_cast<double>(use.PrivateUsage) / kMegabyte;
    };
    CppEditor editor(root());
    const double before = privateMb();
    const auto start = std::chrono::steady_clock::now();
    ASSERT_TRUE(load(editor, path));
    editor.textControl()->controller().ensureLayoutUpToDate();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("COST %d MB level %d: %.0f ms, %.0f MB\n", megabytes, level, ms, privateMb() - before);
}

static std::string costName(const testing::TestParamInfo<std::tuple<int, int>>& info) {
    static const char* const levels[] = {"Full", "Colors", "None"};
    return std::to_string(std::get<0>(info.param)) + "MB_" + levels[std::get<1>(info.param)];
}

INSTANTIATE_TEST_SUITE_P(Sizes, LargeFileCosts, testing::Combine(testing::Values(2, 5, 8, 10, 20, 50), testing::Values(0, 1, 2)), costName);
