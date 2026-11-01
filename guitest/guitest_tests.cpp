#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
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
