#include "DisplayScale.h"
#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <vector>

namespace {

guitest::App launchHarness() {
    return guitest::App(TESTHARNESS_EXE);
}

// A temp folder of many small .cpp files, so the explorer's tree has more rows than fit.
class ManyFilesFolder {
public:
    ManyFilesFolder() {
        path_ = std::filesystem::temp_directory_path() / ("guitest_many_" + std::to_string(::GetTickCount64()));
        std::filesystem::create_directories(path_);
        for (int i = 0; i < 120; ++i) {
            std::ofstream(path_ / ("file_" + std::to_string(1000 + i) + ".cpp")) << "int f" << i << "() { return " << i << "; }\n";
        }
    }
    ~ManyFilesFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    std::string path() const { return path_.string(); }

private:
    std::filesystem::path path_;
};

// Polls until the tree's vertical bar has something to scroll (the explorer fills in on a worker).
bool waitUntilScrollable(guitest::App& app, const std::string& scroll) {
    for (int i = 0; i < 300; ++i) {
        guitest::Reply info = app.scrollInfo(scroll);
        if (info.flag("vVisible") && info.number("vMax") > info.number("vPage") + 1) {
            return true;
        }
        ::Sleep(100);
    }
    return false;
}

}

TEST(GuiTest, TheHarnessStartsAndSpeaksTheAutomationProtocol) {
    guitest::App app = launchHarness();
    EXPECT_TRUE(app.running());
    EXPECT_TRUE(app.ask("{\"cmd\":\"hello\"}").ok());
}

TEST(GuiTest, ANamedViewHasOnScreenBounds) {
    guitest::App app = launchHarness();
    guitest::ScreenRect filter = app.find("filterInput");
    EXPECT_TRUE(filter.visible);
    EXPECT_GT(filter.w, 20);
    EXPECT_GT(filter.h, 10);
}

TEST(GuiTest, ClickingTheFilterBoxFocusesItAndTypingFillsIt) {
    guitest::App app = launchHarness();
    app.click("filterInput");
    EXPECT_EQ("filterInput", app.focusedName());
    app.type(L"Box");
    EXPECT_EQ("Box", app.textOf("filterInput"));
}

TEST(GuiTest, TheMouseWheelScrollsTheExplorerTree) {
    ManyFilesFolder folder;
    guitest::App app(TESTHARNESS_EXE, { folder.path() });
    ASSERT_TRUE(waitUntilScrollable(app, "explorerScroll")) << "the tree never became scrollable";

    double before = app.scrollInfo("explorerScroll").number("vValue");
    app.wheel("explorerTree", -5);   // down
    double down = app.scrollInfo("explorerScroll").number("vValue");
    EXPECT_GT(down, before);

    app.wheel("explorerTree", 5);    // back up
    EXPECT_LT(app.scrollInfo("explorerScroll").number("vValue"), down);
}

TEST(GuiTest, DraggingTheScrollbarThumbScrollsTheExplorerTree) {
    ManyFilesFolder folder;
    guitest::App app(TESTHARNESS_EXE, { folder.path() });
    ASSERT_TRUE(waitUntilScrollable(app, "explorerScroll")) << "the tree never became scrollable";

    guitest::Reply start = app.scrollInfo("explorerScroll");
    ASSERT_GT(start.number("vh"), 0) << "the thumb has no size: " << start.raw();
    POINT thumb = { static_cast<LONG>(start.number("vx") + start.number("vw") / 2),
                    static_cast<LONG>(start.number("vy") + start.number("vh") / 2) };
    app.drag(thumb, POINT{ thumb.x, thumb.y + 80 });

    guitest::Reply end = app.scrollInfo("explorerScroll");
    EXPECT_GT(end.number("vValue"), start.number("vValue"));
    EXPECT_GT(end.number("vy"), start.number("vy"));   // and the thumb followed the mouse
}

TEST(GuiTest, ClickingAnExplorerModeTabSwitchesTheMode) {
    guitest::App app = launchHarness();
    ASSERT_EQ(4, app.segment("explorerModes", 0).number("count"));
    EXPECT_EQ(1, app.segment("explorerModes", 1).number("selected"));   // starts on Symbols
    EXPECT_EQ("Symbols", app.segment("explorerModes", 1).text("label"));

    app.clickSegment("explorerModes", 0);
    guitest::Reply files = app.segment("explorerModes", 0);
    EXPECT_EQ("Files", files.text("label"));
    EXPECT_EQ(0, files.number("selected"));

    app.clickSegment("explorerModes", 3);
    EXPECT_EQ("Analysis", app.segment("explorerModes", 3).text("label"));
    EXPECT_EQ(3, app.segment("explorerModes", 3).number("selected"));

    app.clickSegment("explorerModes", 1);
    EXPECT_EQ(1, app.segment("explorerModes", 1).number("selected"));
}

TEST(GuiTest, SwitchingTheExplorerModeChangesTheTreeContents) {
    ManyFilesFolder folder;
    guitest::App app(TESTHARNESS_EXE, { folder.path() });

    // Symbols (the starting mode): the 120 generated functions, from a background indexing pass.
    std::vector<std::string> symbols;
    for (int i = 0; i < 300; ++i) {
        symbols = app.tree("explorerTree", 200).rowTexts();
        if (symbols.size() == 120) break;
        ::Sleep(100);
    }
    ASSERT_EQ(120u, symbols.size()) << "the Symbols tree never listed the functions";
    EXPECT_NE(std::find(symbols.begin(), symbols.end(), "f1()"), symbols.end());

    app.clickSegment("explorerModes", 0);   // Files: the folder's files, not functions
    std::vector<std::string> files = app.tree("explorerTree", 200).rowTexts();
    for (int i = 0; i < 50 && files == symbols; ++i) {   // the rebuild may land a moment after the click
        ::Sleep(100);
        files = app.tree("explorerTree", 200).rowTexts();
    }
    ASSERT_FALSE(files.empty());
    EXPECT_NE(symbols, files);
    EXPECT_EQ(std::find(files.begin(), files.end(), "f1()"), files.end());

    app.clickSegment("explorerModes", 1);   // back to Symbols
    EXPECT_EQ(symbols, app.tree("explorerTree", 200).rowTexts());
}

TEST(GuiTest, TheFilterBoxTextIsReadableThroughReflection) {
    guitest::App app = launchHarness();
    app.click("filterInput");
    app.type(L"abc");
    EXPECT_EQ("\"abc\"", app.property("filterInput", "text"));
}

TEST(GuiTest, TheDriverWaitsForAPersonToStopUsingTheMouseBeforeInjectingInput) {
    guitest::App app = launchHarness();
    app.click("filterInput");   // settles the baseline
    ::Sleep(100);               // the input clock ticks about every 15 ms; a nudge in the same tick as the click can't be told apart

    // A nudge from outside the driver, as a person's hand would make.
    INPUT nudge[2] = {};
    for (INPUT& n : nudge) {
        n.type = INPUT_MOUSE;
        n.mi.dwFlags = MOUSEEVENTF_MOVE;
    }
    nudge[0].mi.dx = 1;
    nudge[1].mi.dx = -1;
    ASSERT_EQ(2u, ::SendInput(2, nudge, sizeof(INPUT)));

    auto start = std::chrono::steady_clock::now();
    app.click("filterInput");
    auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    EXPECT_GE(waited.count(), (guitest::App::kQuietPeriod - std::chrono::milliseconds(300)).count());
}

namespace {

// box.h with a primary template and an explicit specialization, and four .cpp files that use it.
class TemplateProject {
public:
    TemplateProject() {
        path_ = std::filesystem::temp_directory_path() / ("guitest_tmpl_" + std::to_string(::GetTickCount64()));
        std::filesystem::create_directories(path_);
        write("box.h",
            "#pragma once\n"
            "template <typename T> struct Box { T value; };\n"
            "template <> struct Box<bool> { bool flag; };\n");
        write("a.cpp", "#include \"box.h\"\nBox<int> a;\nBox<bool> flagged;\n");
        write("b.cpp", "#include \"box.h\"\nBox<int> b;\nBox<double> d;\n");
        write("c.cpp", "#include \"box.h\"\nBox<int> c;\n");
        write("d.cpp", "#include \"box.h\"\nBox<bool> e;\n");
    }
    ~TemplateProject() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    std::string path() const { return path_.string(); }
    std::string file(const std::string& name) const { return (path_ / name).string(); }

private:
    void write(const std::string& name, const std::string& text) { std::ofstream(path_ / name, std::ios::binary) << text; }
    std::filesystem::path path_;
};

}

namespace {

// Opens every collapsed row that has children, level by level, until the tree is fully expanded.
void expandAll(guitest::App& app, const std::string& tree) {
    for (int guard = 0; guard < 100; ++guard) {
        bool opened = false;
        for (const guitest::TreeRowInfo& row : app.tree(tree, 200).rows()) {
            if (row.hasChildren && !row.expanded) {
                app.toggleRow(tree, row.text);
                opened = true;
                break;   // rows moved: look again
            }
        }
        if (!opened) {
            return;
        }
    }
}

bool hasRow(const std::vector<guitest::TreeRowInfo>& rows, const std::string& text, int depth = -1) {
    return std::any_of(rows.begin(), rows.end(), [&](const guitest::TreeRowInfo& r) {
        return r.text.find(text) != std::string::npos && (depth < 0 || r.depth == depth);
    });
}

void showTemplates(guitest::App& app, int scope) {
    app.clickSegment("explorerModes", 3);      // Analysis
    app.clickSegment("analysisTabs", 2);       // Templates
    app.clickSegment("macroScope", scope);     // 0 = This file, 1 = Folder
}

// Polls until `ready` is true of the (fully expanded) Templates tree; false on timeout.
template <typename Ready>
bool waitForTemplates(guitest::App& app, Ready ready, int seconds = 30) {
    for (int i = 0; i < seconds * 4; ++i) {
        if (app.tree("explorerTree").rowTexts().size() > 0) {
            expandAll(app, "explorerTree");
            if (ready(app.tree("explorerTree", 200).rows())) {
                return true;
            }
        }
        ::Sleep(250);
    }
    return false;
}

}  // namespace

TEST(GuiTest, FolderScopeTemplatesListOneRowPerTranslationUnit) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<double>"); })) << "the Templates tree never filled in";

    std::vector<guitest::TreeRowInfo> rows = app.tree("explorerTree", 200).rows();
    // Box<int> is used by a.cpp, b.cpp and c.cpp: one child each, at the line of that file's own use.
    auto intRow = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.text.find("Box<int>") != std::string::npos; });
    ASSERT_NE(intRow, rows.end());
    EXPECT_NE(intRow->text.find("3 TUs"), std::string::npos) << intRow->text;
    EXPECT_TRUE(intRow->hasChildren);
    size_t at = static_cast<size_t>(intRow - rows.begin());
    EXPECT_NE(rows[at + 1].text.find("a.cpp"), std::string::npos) << rows[at + 1].text;
    EXPECT_NE(rows[at + 2].text.find("b.cpp"), std::string::npos) << rows[at + 2].text;
    EXPECT_NE(rows[at + 3].text.find("c.cpp"), std::string::npos) << rows[at + 3].text;
    EXPECT_EQ(rows[at + 1].depth, intRow->depth + 1);

    // Box<bool> is an explicit specialization declared in box.h: every TU lands on the same text, so each TU
    // row opens that TU at its #include line instead.
    auto boolRow = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.text.find("Box<bool>") != std::string::npos; });
    ASSERT_NE(boolRow, rows.end());
    EXPECT_TRUE(boolRow->hasChildren) << boolRow->text;
    size_t boolAt = static_cast<size_t>(boolRow - rows.begin());
    std::vector<std::string> unitRows;
    for (size_t i = boolAt + 1; i < rows.size() && rows[i].depth > boolRow->depth; ++i) unitRows.push_back(rows[i].text);
    EXPECT_TRUE(std::any_of(unitRows.begin(), unitRows.end(), [](const std::string& t) { return t.find("a.cpp") != std::string::npos && t.find("#include at line 1") != std::string::npos; }));
    EXPECT_TRUE(std::any_of(unitRows.begin(), unitRows.end(), [](const std::string& t) { return t.find("d.cpp") != std::string::npos && t.find("#include at line 1") != std::string::npos; }));
    // Box<double>, used once, has no per-TU children
    auto doubleRow = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.text.find("Box<double>") != std::string::npos; });
    ASSERT_NE(doubleRow, rows.end());
    EXPECT_FALSE(doubleRow->hasChildren);
}

TEST(GuiTest, TemplateInstantiationRowsShowTheirSizeWhenTheyAreComplete) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<double>"); }));

    // Box<int> { int } is 4 bytes, Box<double> { double } is 8; both are complete (a variable of the type).
    const std::vector<guitest::TreeRowInfo> rows = app.tree("explorerTree", 200).rows();
    auto rowFor = [&](const std::string& type) {
        return std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.text.find(type) != std::string::npos; });
    };
    auto intRow = rowFor("Box<int>");
    auto doubleRow = rowFor("Box<double>");
    ASSERT_NE(intRow, rows.end());
    ASSERT_NE(doubleRow, rows.end());
    EXPECT_NE(intRow->text.find("4 B"), std::string::npos) << intRow->text;
    EXPECT_NE(doubleRow->text.find("8 B"), std::string::npos) << doubleRow->text;
    EXPECT_EQ(intRow->text.find("depth"), std::string::npos) << "depth shows only when arguments nest: " << intRow->text;
}

TEST(GuiTest, ClickingAPerTuTemplateRowOpensThatFileInTheEditor) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "b.cpp"); }));

    app.doubleClickRow("explorerTree", "b.cpp");
    // The editor for b.cpp appears with b.cpp's text (the editor loads on its own thread).
    std::string text;
    for (int i = 0; i < 100 && text.find("Box<double>") == std::string::npos; ++i) {
        try { text = app.textOf("cppEditorText"); } catch (const std::exception&) {}
        if (text.find("Box<double>") == std::string::npos) ::Sleep(100);
    }
    EXPECT_NE(text.find("Box<double> d;"), std::string::npos) << "the editor never showed b.cpp: " << text;
}

TEST(GuiTest, TemplatesFollowTheUnsavedTextOfTheEditor) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });

    // Open a.cpp from the Files tree, then look at its Templates.
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE([&] {
        for (int i = 0; i < 100; ++i) {
            expandAll(app, "explorerTree");
            if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
            ::Sleep(100);
        }
        return false;
    }()) << "a.cpp never showed in the Files tree";
    app.doubleClickRow("explorerTree", "a.cpp");
    for (int i = 0; i < 100; ++i) {
        try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }
    showTemplates(app, 0);   // This file
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<int>"); }));
    EXPECT_FALSE(hasRow(app.tree("explorerTree", 200).rows(), "Box<char>"));

    // A new instantiation typed into the editor - not saved.
    app.click("cppEditorText");
    app.key(VK_END, true);
    app.type(L"Box<char> typed;");
    EXPECT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<char>"); }))
        << "the unsaved Box<char> never reached the Templates view";

    // The file on disk was never touched.
    std::ifstream disk(project.file("a.cpp"), std::ios::binary);
    std::string onDisk((std::istreambuf_iterator<char>(disk)), std::istreambuf_iterator<char>());
    EXPECT_EQ(onDisk.find("Box<char>"), std::string::npos) << "the test wrote the file";
}

TEST(GuiTest, ClickingASpecializationsTuRowOpensThatFile) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "d.cpp"); }));

    // d.cpp only appears under Box<bool>, as its `#include` row.
    app.doubleClickRow("explorerTree", "d.cpp");
    std::string text;
    for (int i = 0; i < 100 && text.find("Box<bool> e;") == std::string::npos; ++i) {
        try { text = app.textOf("cppEditorText"); } catch (const std::exception&) {}
        if (text.find("Box<bool> e;") == std::string::npos) ::Sleep(100);
    }
    EXPECT_NE(text.find("Box<bool> e;"), std::string::npos) << "the editor never showed d.cpp: " << text;
}

namespace {

// Polls the editor's caret until it is on `line` (it moves a moment after the tab opens); the last line seen.
int waitForCaretLine(guitest::App& app, int line) {
    int seen = 0;
    for (int i = 0; i < 100; ++i) {
        try { seen = static_cast<int>(app.caret("cppEditorText").number("line")); } catch (const std::exception&) {}
        if (seen == line) break;
        ::Sleep(100);
    }
    return seen;
}

}  // namespace

TEST(GuiTest, OpeningATemplateRowPutsTheCaretOnItsLine) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "d.cpp"); }));

    // a.cpp's own use of Box<int> is on line 2 (`#include` is line 1).
    app.doubleClickRow("explorerTree", "a.cpp");
    EXPECT_EQ(2, waitForCaretLine(app, 2)) << "the caret did not land on a.cpp's Box<int> line";
}

TEST(GuiTest, OpeningASpecializationsTuRowPutsTheCaretOnTheIncludeLine) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "d.cpp"); }));

    // d.cpp appears only under Box<bool>, at its `#include "box.h"` (line 1).
    app.doubleClickRow("explorerTree", "d.cpp");
    EXPECT_EQ(1, waitForCaretLine(app, 1));
    EXPECT_NE(app.textOf("cppEditorText").find("Box<bool> e;"), std::string::npos);
}

namespace {

// A real CMake project (Visual Studio generator) built in Debug and Release, so the explorer finds MSVC object
// files to read code sizes from. Optimization is off in both so the member functions keep their own COMDATs.
class BuiltTemplateProject {
public:
    BuiltTemplateProject() {
        path_ = std::filesystem::temp_directory_path() / ("guitest_codesize_" + std::to_string(::GetTickCount64()));
        std::filesystem::create_directories(path_);
        write("CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.20)\n"
            "project(codesize CXX)\n"
            "set(CMAKE_CXX_FLAGS_RELEASE \"/Od\")\n"
            "add_library(boxes STATIC a.cpp)\n");
        write("box.h",
            "#pragma once\n"
            "template <typename T> struct Box {\n"
            "    T value;\n"
            "    T get() const { return value; }\n"
            "    T twice() const { return value + value; }\n"
            "};\n");
        write("a.cpp",
            "#include \"box.h\"\n"
            "int use() {\n"
            "    Box<int> a{ 4 };\n"
            "    Box<double> d{ 2.0 };\n"
            "    return a.get() + a.twice() + static_cast<int>(d.get() + d.twice());\n"
            "}\n");
        // CMake only describes a build to a client that asked before the configure.
        std::filesystem::create_directories(path_ / "build" / ".cmake" / "api" / "v1" / "query");
        std::ofstream(path_ / "build" / ".cmake" / "api" / "v1" / "query" / "codemodel-v2").flush();
        // Ninja builds one configuration: without a generator named, CMake takes the newest Visual Studio.
        const std::string generator = std::string(CMAKE_GENERATOR_NAME) == "Ninja" ? "" : " -G \"" CMAKE_GENERATOR_NAME "\"";
        built_ = run("-S . -B build" + generator) && run("--build build --config Debug") && run("--build build --config Release");
    }
    ~BuiltTemplateProject() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    bool built() const { return built_; }
    std::string path() const { return path_.string(); }
    std::string file(const std::string& name) const { return (path_ / name).string(); }
    std::string log() const {
        std::ifstream in(path_ / "cmake.log", std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

private:
    void write(const std::string& name, const std::string& text) { std::ofstream(path_ / name, std::ios::binary) << text; }
    bool run(const std::string& arguments) {
        // cmd strips the outer quotes of the whole line, so the line is quoted once more.
        const std::string line = "cd /d \"" + path_.string() + "\" && \"" CMAKE_EXE_PATH "\" " + arguments + " >> cmake.log 2>&1";
        return std::system(("\"" + line + "\"").c_str()) == 0;
    }
    std::filesystem::path path_;
    bool built_ = false;
};

// The text of the first row mentioning `type`, "" when there is none.
std::string rowText(guitest::App& app, const std::string& type) {
    for (const guitest::TreeRowInfo& row : app.tree("explorerTree", 200).rows()) {
        if (row.text.find(type) != std::string::npos) {
            return row.text;
        }
    }
    return std::string();
}

// Opens `name` from the Files tree and waits for its text to reach the editor.
void openFromFilesTree(guitest::App& app, const std::string& name, const std::string& expectedText) {
    app.clickSegment("explorerModes", 0);
    for (int i = 0; i < 100; ++i) {
        expandAll(app, "explorerTree");
        if (hasRow(app.tree("explorerTree", 50).rows(), name)) {
            break;
        }
        ::Sleep(100);
    }
    app.doubleClickRow("explorerTree", name);
    for (int i = 0; i < 100; ++i) {
        try {
            if (app.textOf("cppEditorText").find(expectedText) != std::string::npos) {
                return;
            }
        } catch (const std::exception&) {}
        ::Sleep(100);
    }
}

}  // namespace

TEST(GuiTest, TemplatesShowCodeSizeFromTheObjectFilesAndASwitchPicksTheConfiguration) {
    BuiltTemplateProject project;
    if (!project.built()) {
        GTEST_SKIP() << "could not configure and build the sample project with CMake:\n" << project.log();
    }
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    // Indexing has to finish first: the staleness check needs the include graph.
    openFromFilesTree(app, "a.cpp", "Box<int> a");
    showTemplates(app, 0);   // This file

    auto hasSize = [](const auto& rows) {
        return std::any_of(rows.begin(), rows.end(), [](const auto& r) { return r.text.find("Box<int>") != std::string::npos && r.text.find("code ") != std::string::npos; });
    };
    ASSERT_TRUE(waitForTemplates(app, hasSize, 60)) << "no code size ever showed; rows: " << rowText(app, "Box<int>");

    // Both configurations were built, so the switch is there with both, and one is selected.
    ASSERT_TRUE(app.find("configHost").visible) << "the configuration switch is hidden with two configurations built";
    guitest::Reply first = app.segment("codeSizeConfig", 0);
    ASSERT_EQ(2, first.number("count"));
    const int selected = static_cast<int>(first.number("selected"));
    ASSERT_TRUE(selected == 0 || selected == 1);
    const std::string shown = app.segment("codeSizeConfig", selected).text("label");
    const std::string other = app.segment("codeSizeConfig", 1 - selected).text("label");
    EXPECT_NE(rowText(app, "Box<int>").find("(" + shown + ")"), std::string::npos) << rowText(app, "Box<int>");

    // Picking the other one re-reads the sizes from its object files.
    app.clickSegment("codeSizeConfig", 1 - selected);
    ASSERT_TRUE(waitForTemplates(app, [&](const auto& rows) {
        return std::any_of(rows.begin(), rows.end(), [&](const auto& r) { return r.text.find("Box<int>") != std::string::npos && r.text.find("(" + other + ")") != std::string::npos; });
    }, 60)) << "the sizes never switched to " << other << ": " << rowText(app, "Box<int>");

    // Text the build has not seen is out of date: no sizes, and the view says why.
    app.click("cppEditorText");
    app.key(VK_END, true);
    app.type(L"Box<char> typed;");
    EXPECT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<char>") && hasRow(rows, "build out of date"); }, 60))
        << "unsaved text should say the build is out of date";
}

TEST(GuiTest, TemplatesOfAFolderWithoutACMakeBuildSayNothingAboutCodeSize) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    showTemplates(app, 1);
    ASSERT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<double>"); }));
    const std::vector<guitest::TreeRowInfo> rows = app.tree("explorerTree", 200).rows();
    EXPECT_FALSE(hasRow(rows, "code size")) << "no build system, so no message";
    EXPECT_FALSE(hasRow(rows, "not built"));
    EXPECT_FALSE(app.find("configHost").visible) << "nothing to choose between";
}

TEST(GuiTest, TheFileMenuOpensAndListsItsItems) {
    guitest::App app = launchHarness();
    std::vector<guitest::MenuEntry> items = app.openMenu("testharnessMenuBar", "File");
    auto has = [&](const std::string& text) {
        return std::any_of(items.begin(), items.end(), [&](const guitest::MenuEntry& e) { return !e.separator && e.text == text; });
    };
    EXPECT_TRUE(has("Open Folder..."));
    EXPECT_TRUE(has("Open C++"));
    EXPECT_TRUE(has("Save"));
    EXPECT_TRUE(has("Close Tab"));

    app.closeMenu();
    EXPECT_FALSE(app.ask("{\"cmd\":\"popupMenu\"}").ok()) << "the menu should be closed";
}

TEST(GuiTest, AnOpenDesignerFollowsALiveThemeSwitch) {
    std::filesystem::path folder = std::filesystem::temp_directory_path() / ("guitest_theme_" + std::to_string(::GetTickCount64()));
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "frag.newui") <<
        "{ type: \"SubView\", visible: true, name: \"fragRoot\", childViews: [ { type: \"Label\", name: \"fragLabel\", text: \"hi\" } ] }\n";
    {
        guitest::App app(TESTHARNESS_EXE, { folder.string() });
        app.clickSegment("explorerModes", 0);
        ASSERT_TRUE([&] {
            for (int i = 0; i < 100; ++i) {
                expandAll(app, "explorerTree");
                if (hasRow(app.tree("explorerTree", 50).rows(), "frag.newui")) return true;
                ::Sleep(100);
            }
            return false;
        }());
        app.doubleClickRow("explorerTree", "frag.newui");
        for (int i = 0; i < 100; ++i) {
            try { if (app.find("workspaceStatusBar").visible) break; } catch (const std::exception&) {}
            ::Sleep(100);
        }
        app.waitIdle();

        const unsigned statusBefore = app.colorOf("workspaceStatusBar");
        const unsigned paneBefore = app.colorOf("workspaceAnimationPane");

        app.chooseMenuItem("testharnessMenuBar", "File", "Toggle Test Theme");
        EXPECT_EQ(0x40A060u, app.colorOf("workspaceStatusBar"));
        EXPECT_EQ(0x304050u, app.colorOf("workspaceAnimationPane"));

        app.chooseMenuItem("testharnessMenuBar", "File", "Toggle Test Theme");
        EXPECT_EQ(statusBefore, app.colorOf("workspaceStatusBar"));
        EXPECT_EQ(paneBefore, app.colorOf("workspaceAnimationPane"));
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
}

namespace {

// Opens `fileName` (written into a fresh temp folder) in the designer; returns the folder.
std::filesystem::path openDesignerOn(guitest::App*& out, const std::string& fileName, const std::string& text) {
    std::filesystem::path folder = std::filesystem::temp_directory_path() / ("guitest_drop_" + std::to_string(::GetTickCount64()));
    std::filesystem::create_directories(folder);
    std::ofstream(folder / fileName) << text;
    out = new guitest::App(TESTHARNESS_EXE, { folder.string() });
    guitest::App& app = *out;
    app.clickSegment("explorerModes", 0);
    for (int i = 0; i < 100; ++i) {
        expandAll(app, "explorerTree");
        if (hasRow(app.tree("explorerTree", 50).rows(), fileName)) break;
        ::Sleep(100);
    }
    app.doubleClickRow("explorerTree", fileName);
    for (int i = 0; i < 100; ++i) {
        try { if (app.find("toolboxTreeView").visible) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }
    app.waitIdle();
    return folder;
}

// Drags the Toolbox's Button entry onto the middle of the named canvas view; returns the new button's
// screen rect (it is the only Button there, named button1 by the designer).
guitest::ScreenRect dropAButtonOn(guitest::App& app, const std::string& target) {
    guitest::TreeRowInfo row;
    std::string toolbox;
    for (const guitest::TreeRowInfo& r : app.tree("toolboxTreeView", 200).rows()) {
        toolbox += r.text + " ";
        if (r.text == "Button" && row.text.empty()) {
            row = r;
        }
    }
    if (row.text.empty()) {
        throw std::runtime_error("no Button row in the Toolbox: " + toolbox);
    }
    const POINT from{ static_cast<LONG>(row.x + row.w / 2), static_cast<LONG>(row.y + row.h / 2) };
    // The artboard stays centered even when it's wider than the canvas area, so its left part can sit under the
    // Toolbox: drop into the part of it that shows (its overlap with the canvas area).
    const guitest::ScreenRect canvas = app.find(target);
    const guitest::ScreenRect well = app.find("workspaceCanvasWell");
    const double left = canvas.x > well.x ? canvas.x : well.x;
    const double top = canvas.y > well.y ? canvas.y : well.y;
    const POINT to{ static_cast<LONG>(left + 40), static_cast<LONG>(top + 40) };
    app.dragAndDrop(from, to);
    for (int i = 0; i < 50; ++i) {
        try { return app.find("button1"); } catch (const std::exception&) {}
        ::Sleep(100);
    }
    std::string outline;
    for (const guitest::TreeRowInfo& r : app.tree("documentOutlineTreeView", 50).rows()) {
        outline += std::string(r.depth * 2, ' ') + r.text + "\n";
    }
    throw std::runtime_error("no button1 after the drop from (" + std::to_string(from.x) + "," + std::to_string(from.y) + ") to (" + std::to_string(to.x) + "," + std::to_string(to.y) + "); outline:\n" + outline);
}

}

// A Button dragged from the Toolbox lands at the default width (120) and its own height, and stays
// that size once laid out - in a free-position fragment and a flex one (which may stretch the width).
// Sizes in a layout are pixels, whatever the display's scaling.
TEST(GuiTest, AControlDroppedFromTheToolboxKeepsTheNewControlSize) {
    struct Case { const char* layout; bool exactWidth; };
    for (const Case& c : { Case{ "", true }, Case{ "layout: { type: \"FlexLayout\" }, ", false } }) {
        SCOPED_TRACE(c.layout[0] == 0 ? "no layout" : c.layout);
        guitest::App* appPtr = nullptr;
        const std::filesystem::path folder = openDesignerOn(appPtr, "drop.newui",
            std::string("{ type: \"SubView\", visible: true, name: \"dropRoot\", ") + c.layout +
            "desiredSize: { type: \"Size\", width: 400, height: 300 }, desiredSizeOverride: true, childViews: [] }\n");
        {
            std::unique_ptr<guitest::App> app(appPtr);
            const guitest::ScreenRect button = dropAButtonOn(*app, "dropRoot");
            ASSERT_TRUE(button.visible);
            if (c.exactWidth) {
                EXPECT_NEAR(button.w, 120, 2) << "width";
            } else {
                EXPECT_GE(button.w, 120 - 2) << "width";
            }
            const std::string desired = app->property("button1", "desiredSize");
            const std::size_t at = desired.find("\"height\"");
            ASSERT_NE(at, std::string::npos) << desired;
            const double ownHeight = std::atof(desired.c_str() + desired.find(':', at) + 1);
            EXPECT_GT(ownHeight, 0.0);
            EXPECT_NEAR(button.h, ownHeight, 2) << "height";
            app->waitIdle();
            EXPECT_NEAR(app->find("button1").h, button.h, 1) << "the button changed size after the drop";
        }
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }
}

TEST(GuiTest, TheDesignerProblemsPopupTakesKeyboardFocusAndGivesItBackOnEscape) {
    std::filesystem::path folder = std::filesystem::temp_directory_path() / ("guitest_popup_" + std::to_string(::GetTickCount64()));
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "frag.newui") <<
        "{ rootView: { type: \"RootView\", components: [ { type: \"BadController\", name: \"badController\" } ],\n"
        "  childViews: [ { type: \"Button\", name: \"okButton\", text: \"OK\", visible: true,\n"
        "    delegates: { onClick: [ \"badController@BadController.onOk\" ] } } ] } }\n";
    std::ofstream(folder / "BadController.h") << "#pragma once\nstruct BadController {\n    NoSuchType member;\n};\n";
    {
        guitest::App app(TESTHARNESS_EXE, { folder.string() });
        app.clickSegment("explorerModes", 0);
        ASSERT_TRUE([&] {
            for (int i = 0; i < 100; ++i) {
                expandAll(app, "explorerTree");
                if (hasRow(app.tree("explorerTree", 50).rows(), "frag.newui")) return true;
                ::Sleep(100);
            }
            return false;
        }());
        app.doubleClickRow("explorerTree", "frag.newui");

        // The header is checked on a worker; the status bar says "N problems" once it is done.
        bool shown = false;
        for (int i = 0; i < 300 && !shown; ++i) {
            try { shown = app.find("workspaceIssuesLabel").visible; } catch (const std::exception&) {}
            if (!shown) ::Sleep(100);
        }
        ASSERT_TRUE(shown) << "the problems indicator never appeared";
        app.waitIdle();
        EXPECT_FALSE(app.popupOpen());
        const std::string focusBefore = app.focusedName();

        app.click("workspaceIssuesLabel");
        bool open = false;
        for (int i = 0; i < 50 && !open; ++i) {
            open = app.popupOpen();
            if (!open) ::Sleep(100);
        }
        ASSERT_TRUE(open) << "clicking the indicator did not open the popup";
        EXPECT_TRUE(app.popupIsForeground()) << "the popup should hold the OS foreground";

        // Escape reaches the popup (it has the keyboard) and closes it.
        app.key(VK_ESCAPE);
        bool closed = false;
        for (int i = 0; i < 50 && !closed; ++i) {
            closed = !app.popupOpen();
            if (!closed) ::Sleep(100);
        }
        EXPECT_TRUE(closed) << "Escape did not close the popup";
        app.waitIdle();
        EXPECT_TRUE(app.mainWindowIsForeground()) << "the main window should get the foreground back";
        EXPECT_EQ(focusBefore, app.focusedName()) << "focus did not return to where it was";
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
}

TEST(GuiTest, AHeldKeyRepeatsInTheEditorAndStopsWhenReleased) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });

    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE([&] {
        for (int i = 0; i < 100; ++i) {
            expandAll(app, "explorerTree");
            if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
            ::Sleep(100);
        }
        return false;
    }());
    app.doubleClickRow("explorerTree", "a.cpp");
    for (int i = 0; i < 100; ++i) {
        try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }
    app.click("cppEditorText");
    // Plain Home/End stay on the line; Ctrl+Home/End go to the document's start/end.
    app.holdKey(VK_UP, 8);
    app.key(VK_END);
    EXPECT_EQ(1, static_cast<int>(app.caret("cppEditorText").number("line")));
    EXPECT_EQ(17, static_cast<int>(app.caret("cppEditorText").number("column"))) << "End should stop at the end of line 1";
    app.key(VK_END, true);
    const int lastLine = static_cast<int>(app.caret("cppEditorText").number("line"));
    EXPECT_GT(lastLine, 1) << "Ctrl+End should reach the document's last line";
    app.key(VK_HOME, true);
    ASSERT_EQ(1, static_cast<int>(app.caret("cppEditorText").number("line"))) << "Ctrl+Home should reach the first line";
    ASSERT_EQ(1, static_cast<int>(app.caret("cppEditorText").number("column")));

    // Seven key-downs on one press: the caret moves seven columns (line 1 is `#include "box.h"`).
    app.holdKey(VK_RIGHT, 7);
    EXPECT_EQ(8, static_cast<int>(app.caret("cppEditorText").number("column")));
    app.holdKey(VK_LEFT, 3);
    EXPECT_EQ(5, static_cast<int>(app.caret("cppEditorText").number("column")));

    // A held character key types it once per repeat; nothing more arrives after the release.
    app.key(VK_END);
    const std::string before = app.textOf("cppEditorText");
    app.holdKey('X', 5);
    app.waitIdle();
    const std::string after = app.textOf("cppEditorText");
    EXPECT_EQ(before.size() + 5, after.size());
    std::string lowered = after;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    EXPECT_NE(lowered.find("xxxxx"), std::string::npos) << "expected five x's at the caret, got: " << after;   // case: Caps Lock may be on
    ::Sleep(300);
    EXPECT_EQ(after, app.textOf("cppEditorText")) << "text kept changing after the key was released";
}

TEST(GuiTest, RepeatsFoldedIntoOneMessageStillActOncePerRepeat) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });

    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE([&] {
        for (int i = 0; i < 100; ++i) {
            expandAll(app, "explorerTree");
            if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
            ::Sleep(100);
        }
        return false;
    }());
    app.doubleClickRow("explorerTree", "a.cpp");
    for (int i = 0; i < 100; ++i) {
        try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    ASSERT_EQ(1, static_cast<int>(app.caret("cppEditorText").number("line")));

    // intervalMs 0 sends the key-downs in one batch, which Windows delivers as one message with a repeat count.
    app.holdKey(VK_RIGHT, 7, 0);
    EXPECT_EQ(8, static_cast<int>(app.caret("cppEditorText").number("column")));
    app.key(VK_END);
    const std::string before = app.textOf("cppEditorText");
    app.holdKey('X', 5, 0);
    EXPECT_EQ(before.size() + 5, app.textOf("cppEditorText").size());
}

TEST(GuiTest, SavingFromTheFileMenuWritesTheEditedFileToDisk) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });

    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE([&] {
        for (int i = 0; i < 100; ++i) {
            expandAll(app, "explorerTree");
            if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
            ::Sleep(100);
        }
        return false;
    }());
    app.doubleClickRow("explorerTree", "a.cpp");
    for (int i = 0; i < 100; ++i) {
        try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }

    app.click("cppEditorText");
    app.key(VK_END, true);
    app.type(L"Box<char> typed;");
    auto onDisk = [&] {
        std::ifstream in(project.file("a.cpp"), std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    EXPECT_EQ(onDisk().find("Box<char> typed;"), std::string::npos) << "not saved yet";

    app.chooseMenuItem("testharnessMenuBar", "File", "Save");
    std::string saved;
    for (int i = 0; i < 50 && saved.find("Box<char> typed;") == std::string::npos; ++i) {
        saved = onDisk();
        if (saved.find("Box<char> typed;") == std::string::npos) ::Sleep(100);
    }
    EXPECT_NE(saved.find("Box<char> typed;"), std::string::npos) << "File > Save did not write the file";

    // The Templates view now reads the saved file and still has the new instantiation.
    showTemplates(app, 0);
    EXPECT_TRUE(waitForTemplates(app, [](const auto& rows) { return hasRow(rows, "Box<char>"); }));
}

namespace {

bool inside(const RECT& outer, const guitest::ScreenRect& r) {
    return r.x >= outer.left - 1 && r.y >= outer.top - 1 && r.x + r.w <= outer.right + 1 && r.y + r.h <= outer.bottom + 1;
}

// Polls until the window reports `dpi` (a DPI change reaches the window a moment after the move).
bool waitForWindowDpi(guitest::App& app, unsigned dpi) {
    for (int i = 0; i < 60; ++i) {
        if (app.windowDpi() == dpi) {
            return true;
        }
        ::Sleep(50);
    }
    return false;
}

}

// CCE-25: Ctrl+F, Alt+Enter puts a cursor on every match, typing edits them all; Esc is back to one cursor.
TEST(GuiTest, AltEnterInFindPutsACursorOnEveryMatchAndTypingEditsThemAll) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });

    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE([&] {
        for (int i = 0; i < 100; ++i) {
            expandAll(app, "explorerTree");
            if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
            ::Sleep(100);
        }
        return false;
    }());
    app.doubleClickRow("explorerTree", "a.cpp");
    for (int i = 0; i < 100; ++i) {
        try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
        ::Sleep(100);
    }
    ASSERT_EQ(app.textOf("cppEditorText"), "#include \"box.h\"\nBox<int> a;\nBox<bool> flagged;\n");

    app.click("cppEditorText");
    app.key('F', true);        // Ctrl+F: the Find field is focused, its seed selected
    app.type(L"Box");          // replaces the seed; matches "box" in the include too (case-insensitive)
    ASSERT_EQ(app.textOf("findInput"), "Box");
    ASSERT_EQ(app.property("findbar", "visible"), "true");
    app.key(VK_RETURN, false, false, true);   // Alt+Enter
    ASSERT_EQ(app.property("findbar", "visible"), "false") << "Alt+Enter should close the bar";
    app.type(L"Crate");
    EXPECT_EQ(app.textOf("cppEditorText"), "#include \"Crate.h\"\nCrate<int> a;\nCrate<bool> flagged;\n")
        << "every match should have been replaced by what was typed";

    app.key(VK_ESCAPE);        // back to one cursor
    app.type(L"Q");
    const std::string after = app.textOf("cppEditorText");
    EXPECT_EQ(std::count(after.begin(), after.end(), 'Q'), 1) << "after Esc only one cursor should type: " << after;
}

namespace {
    // Opens the template project's a.cpp in the editor and waits for its text.
    void openACpp(guitest::App& app) {
        app.clickSegment("explorerModes", 0);
        ASSERT_TRUE([&] {
            for (int i = 0; i < 100; ++i) {
                expandAll(app, "explorerTree");
                if (hasRow(app.tree("explorerTree", 50).rows(), "a.cpp")) return true;
                ::Sleep(100);
            }
            return false;
        }());
        app.doubleClickRow("explorerTree", "a.cpp");
        for (int i = 0; i < 100; ++i) {
            try { if (app.textOf("cppEditorText").find("Box<int> a;") != std::string::npos) break; } catch (const std::exception&) {}
            ::Sleep(100);
        }
        ASSERT_EQ(app.textOf("cppEditorText"), "#include \"box.h\"\nBox<int> a;\nBox<bool> flagged;\n");
    }

    // The screen y of a (1-based) editor line, found by clicking down the text (line only grows with y).
    LONG lineY(guitest::App& app, int line) {
        const guitest::ScreenRect editor = app.find("cppEditorText");
        const LONG x = static_cast<LONG>(editor.x + editor.w / 2);
        LONG lo = static_cast<LONG>(editor.y);
        LONG hi = static_cast<LONG>(editor.y + editor.h - 1);
        while (hi - lo > 1) {
            const LONG mid = (lo + hi) / 2;
            app.clickAt(POINT{ x, mid });
            if (static_cast<int>(app.caret("cppEditorText").number("line")) < line) {
                lo = mid;
            } else {
                hi = mid;
            }
        }
        return hi;
    }

    bool putOnClipboard(const std::wstring& text) {
        if (!::OpenClipboard(nullptr)) return false;
        ::EmptyClipboard();
        HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
        bool ok = false;
        if (memory != nullptr) {
            std::memcpy(::GlobalLock(memory), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
            ::GlobalUnlock(memory);
            ok = ::SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
        }
        ::CloseClipboard();
        return ok;
    }
}

// Ctrl+D selects the word, then adds the next one (case and whole word: "box.h" is left alone); typing edits both.
TEST(GuiTest, CtrlDAddsTheNextOccurrenceAndTypingEditsBoth) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    openACpp(app);

    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.key(VK_DOWN);   // line 2, at the start of "Box<int>"
    ASSERT_EQ(2, static_cast<int>(app.caret("cppEditorText").number("line")));
    app.key('D', true);
    app.key('D', true);
    app.type(L"Crate");
    EXPECT_EQ(app.textOf("cppEditorText"), "#include \"box.h\"\nCrate<int> a;\nCrate<bool> flagged;\n");
    app.key(VK_ESCAPE);
}

// Alt+click and Ctrl+Alt+click add cursors (at the ends of the lines clicked); typing and a paste with one line per
// cursor then go to each line.
TEST(GuiTest, AltClickAndCtrlAltClickAddCursorsAndAPasteGivesEachItsLine) {
    TemplateProject project;
    guitest::App app(TESTHARNESS_EXE, { project.path() });
    openACpp(app);

    const LONG y1 = lineY(app, 1);
    const LONG y2 = lineY(app, 2);
    const LONG y3 = lineY(app, 3);
    const guitest::ScreenRect editor = app.find("cppEditorText");
    const LONG x = static_cast<LONG>(editor.x + editor.w / 2);   // past every line's end: the caret lands at the end

    app.clickAt(POINT{ x, y2 });
    app.modifiedClickAt(POINT{ x, y3 }, false, false, true);   // Alt+click
    app.modifiedClickAt(POINT{ x, y1 }, true, false, true);    // Ctrl+Alt+click
    app.type(L";");
    EXPECT_EQ(app.textOf("cppEditorText"), "#include \"box.h\";\nBox<int> a;;\nBox<bool> flagged;;\n")
        << "every cursor should have typed (and Alt must not have left the menu bar holding the keys)";

    ASSERT_TRUE(putOnClipboard(L"A\r\nB\r\nC"));
    app.key('V', true);
    EXPECT_EQ(app.textOf("cppEditorText"), "#include \"box.h\";A\nBox<int> a;;B\nBox<bool> flagged;;C\n");
    app.key(VK_ESCAPE);
}

// Changes the real display scaling of a second monitor (restored afterwards), so it needs two monitors.
TEST(GuiTest, TheWindowSurvivesADpiRoundTripBetweenTwoMonitors) {
    std::vector<guitest::MonitorInfo> all = guitest::monitors();
    const guitest::MonitorInfo* primary = nullptr;
    const guitest::MonitorInfo* other = nullptr;
    for (const guitest::MonitorInfo& m : all) {
        (m.primary ? primary : other) = &m;
    }
    if (primary == nullptr || other == nullptr || primary->dpi != 96 || other->dpi != 96) {
        GTEST_SKIP() << "needs a primary and a second monitor, both at 100%";
    }

    guitest::App app = launchHarness();
    app.waitIdle();   // the pipe opens before the window shows
    app.moveWindowTo(POINT{ primary->bounds.left + 80, primary->bounds.top + 80 });
    ASSERT_TRUE(waitForWindowDpi(app, 96));
    auto dragTo = [&app](LONG x, LONG y) {
        RECT r = app.windowRect();
        app.dragWindowBy(x - r.left, y - r.top);
    };
    guitest::ScreenRect filter0 = app.find("filterInput");
    guitest::ScreenRect scroll0 = app.find("explorerScroll");
    RECT window0 = app.windowRect();
    ASSERT_TRUE(inside(window0, filter0) && inside(window0, scroll0));

    {
        guitest::ScopedMonitorScale scale(other->deviceName, 150);   // restores 100% when it goes out of scope
        dragTo(other->bounds.left + 80, other->bounds.top + 80);   // by the title bar, like a person
        ASSERT_TRUE(waitForWindowDpi(app, 144)) << "the window never reported 144 DPI";
        app.waitIdle();

        RECT window = app.windowRect();
        guitest::ScreenRect filter = app.find("filterInput");
        guitest::ScreenRect scroll = app.find("explorerScroll");
        EXPECT_GT(window.right - window.left, window0.right - window0.left);   // Windows' suggested rect is larger
        EXPECT_TRUE(filter.visible);
        EXPECT_TRUE(inside(window, filter)) << "filter box outside the window";
        EXPECT_TRUE(inside(window, scroll)) << "explorer tree outside the window";
        EXPECT_GE(scroll.y + scroll.h, window.bottom - 60) << "the tree stopped short of the bottom: stale layout";

        // And the real input still lands where the views are drawn.
        app.click("filterInput");
        app.type(L"ab");
        EXPECT_EQ(app.textOf("filterInput"), "ab");
        app.key(VK_BACK);
        app.key(VK_BACK);
    }

    dragTo(primary->bounds.left + 80, primary->bounds.top + 80);
    ASSERT_TRUE(waitForWindowDpi(app, 96)) << "the window never went back to 96 DPI";
    app.waitIdle();
    for (int i = 0; i < 40 && std::abs((app.windowRect().right - app.windowRect().left) - (window0.right - window0.left)) > 2; ++i) {
        ::Sleep(50);   // the frame applies Windows' suggested rect a moment after the DPI changes
    }
    guitest::ScreenRect filter1 = app.find("filterInput");
    guitest::ScreenRect scroll1 = app.find("explorerScroll");
    RECT window1 = app.windowRect();
    EXPECT_NEAR(window1.right - window1.left, window0.right - window0.left, 2);
    EXPECT_NEAR(window1.bottom - window1.top, window0.bottom - window0.top, 2);
    EXPECT_NEAR(filter1.w, filter0.w, 2);
    EXPECT_NEAR(filter1.h, filter0.h, 2);
    EXPECT_NEAR(scroll1.h, scroll0.h, 2);
}

namespace {

std::uint32_t fixtureLine(const std::string& marker) {
    std::ifstream in(DEBUG_FIXTURE_SOURCE);
    std::string text;
    std::uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

// Arguments for a harness with the debug fixture's folder open; F5 then launches the fixture.
std::vector<std::string> debugFixtureArgs() {
    return { std::filesystem::path(DEBUG_FIXTURE_SOURCE).parent_path().string(), "--debug-exe", DEBUG_FIXTURE_EXE };
}

// Opens target.cpp in a tab and waits for it to load.
void openFixtureSource(guitest::App& app) {
    app.clickSegment("explorerModes", 0);   // Files
    bool listed = false;
    for (int i = 0; i < 100 && !listed; ++i) {
        expandAll(app, "explorerTree");
        listed = hasRow(app.tree("explorerTree", 50).rows(), "target.cpp");
        if (!listed) {
            ::Sleep(100);
        }
    }
    if (!listed) {
        throw std::runtime_error("target.cpp never appeared in the explorer");
    }
    app.doubleClickRow("explorerTree", "target.cpp");
    for (int i = 0; i < 100; ++i) {
        try {
            if (app.textOf("cppEditorText").find("MARK_SUM") != std::string::npos) {
                return;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    throw std::runtime_error("target.cpp never loaded in the editor");
}

// Polls the debug panel until it contains `needle`.
bool debugPanelShows(guitest::App& app, const std::string& needle) {
    for (int i = 0; i < 200; ++i) {
        try {
            if (app.textOf("debugStatus").find(needle) != std::string::npos) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    return false;
}

std::string at(std::uint32_t line) {
    return "target.cpp:" + std::to_string(line);
}

}

TEST(GuiTest, F9SetsABreakpointAndF5F10StepThroughTheFixture) {
    const std::uint32_t sumLine = fixtureLine("MARK_SUM");
    const std::uint32_t afterLine = fixtureLine("MARK_AFTER");
    ASSERT_NE(sumLine, 0u);
    guitest::App app(TESTHARNESS_EXE, debugFixtureArgs());
    openFixtureSource(app);

    // Caret to the MARK_SUM line, then F9 toggles the breakpoint there.
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    for (std::uint32_t i = 1; i < sumLine; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(static_cast<int>(sumLine), static_cast<int>(app.caret("cppEditorText").number("line")));
    app.key(VK_F9);

    // F9 itself lists the breakpoint in the panel ("target.cpp:14"), so wait for the pause before looking for the line.
    app.key(VK_F5);   // not debugging: launches, runs past the loader stop, stops at the breakpoint
    ASSERT_TRUE(debugPanelShows(app, "Paused")) << app.textOf("debugStatus");
    EXPECT_NE(app.textOf("debugStatus").find("=> cppdebug_fixture!compute  " + at(sumLine)), std::string::npos)
        << app.textOf("debugStatus");

    app.key(VK_F10);   // step over: the next line
    EXPECT_TRUE(debugPanelShows(app, "=> cppdebug_fixture!compute  " + at(afterLine))) << app.textOf("debugStatus");

    app.key(VK_F5);    // continue: the fixture runs to its end
    EXPECT_TRUE(debugPanelShows(app, "Exited")) << app.textOf("debugStatus");
}

TEST(GuiTest, ClickingTheGutterSetsABreakpointThatStopsTheLaunch) {
    const std::uint32_t sumLine = fixtureLine("MARK_SUM");
    ASSERT_NE(sumLine, 0u);
    guitest::App app(TESTHARNESS_EXE, debugFixtureArgs());
    openFixtureSource(app);

    // Find the screen y of the MARK_SUM line: click down the text until the caret reports it (the line number only
    // grows with y, so bisect).
    guitest::ScreenRect editor = app.find("cppEditorText");
    const LONG textX = static_cast<LONG>(editor.x + editor.w / 2);
    LONG lo = static_cast<LONG>(editor.y);
    LONG hi = static_cast<LONG>(editor.y + editor.h - 1);
    while (hi - lo > 1) {
        const LONG mid = (lo + hi) / 2;
        app.clickAt(POINT{ textX, mid });
        if (static_cast<std::uint32_t>(app.caret("cppEditorText").number("line")) < sumLine) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    app.clickAt(POINT{ textX, hi });
    ASSERT_EQ(static_cast<int>(sumLine), static_cast<int>(app.caret("cppEditorText").number("line"))) << "could not locate the line on screen";

    app.clickAt(POINT{ static_cast<LONG>(editor.x + 8), hi });   // the mark column, left of the line numbers
    app.key(VK_F5);   // launches; only a breakpoint stops it before the fixture exits
    ASSERT_TRUE(debugPanelShows(app, "Paused")) << "the gutter click set no breakpoint: " << app.textOf("debugStatus");
    EXPECT_NE(app.textOf("debugStatus").find("=> cppdebug_fixture!compute  " + at(sumLine)), std::string::npos)
        << app.textOf("debugStatus");
}

// Visual Studio hosting the real extension. Needs a NativeEditControls.dll built with CPPTOOLS_VS_AUTOMATION
// deployed to the Experimental instance (F5 once), and runs only with --vs-folder=<folder to open>.
TEST(GuiTestVs, TheExplorerInsideVisualStudioAnswersAndTakesTyping) {
    std::string folder;
    {
        std::string command = ::GetCommandLineA();
        const std::string flag = "--vs-folder=";
        size_t at = command.find(flag);
        if (at != std::string::npos) {
            at += flag.size();
            bool quoted = at < command.size() && command[at] == '"';
            size_t end = quoted ? command.find('"', at + 1) : command.find(' ', at);
            folder = command.substr(at + (quoted ? 1 : 0), end == std::string::npos ? std::string::npos : end - at - (quoted ? 1 : 0));
        }
    }
    if (folder.empty()) {
        GTEST_SKIP() << "run with --vs-folder=<folder> to drive the Experimental instance";
    }
    guitest::App::VisualStudio vs;
    vs.openPath = folder;
    guitest::App app(vs);

    // The explorer is built when the folder opens; poll for it.
    bool found = false;
    for (int i = 0; i < 600 && !found; ++i) {
        try {
            found = app.find("filterInput").visible;
        } catch (const std::exception&) {
            ::Sleep(100);
        }
    }
    ASSERT_TRUE(found) << "the explorer's filter box never appeared";

    app.click("filterInput");
    app.type(L"ab");
    EXPECT_EQ(app.textOf("filterInput"), "ab");
}
