// GUI test of project-wide edits (docs/class-view-plan.md CL-3c exit test): a member used in three files renamed from
// the diagram with F2 changes every use and one undo restores all three; a value field made a pointer rewrites its
// uses; a rename touching a macro body reports it; a rename touching 8 files that aren't open uses hidden buffers and
// the strip above the editors, whose Undo restores them and whose Save all writes them.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=ProjectEdit*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

class TempFolder {
public:
    TempFolder() {
        path_ = fs::temp_directory_path() / ("codetools_projectedit_" + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path project() const { return path_ / "project"; }
    fs::path session() const { return path_ / "session.json5"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }

private:
    fs::path path_;
};

bool waitFor(std::chrono::milliseconds timeout, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    return false;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string unquoted(const std::string& value) {
    return value.size() >= 2 && value.front() == '"' && value.back() == '"' ? value.substr(1, value.size() - 2) : value;
}

const char* kTree = "explorerTree";
const char* kCanvas = "diagramCanvas";

std::vector<guitest::DrawnItem> drawn(guitest::App& app, const std::string& kind) {
    std::vector<guitest::DrawnItem> out;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        if (item.kind == kind) {
            out.push_back(item);
        }
    }
    return out;
}

guitest::DrawnItem itemWith(guitest::App& app, const std::string& kind, const std::string& text) {
    for (const guitest::DrawnItem& item : drawn(app, kind)) {
        if (item.text == text) {
            return item;
        }
    }
    return guitest::DrawnItem();
}

std::string describe(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        out += "  " + item.kind + ": " + item.text + (item.detail.empty() ? "" : " [" + item.detail + "]") + "\n";
    }
    return out;
}

guitest::TreeRowInfo rowWith(guitest::App& app, const std::string& text) {
    for (const guitest::TreeRowInfo& row : app.tree(kTree, 400).rows()) {
        if (row.text.find(text) != std::string::npos) {
            return row;
        }
    }
    return guitest::TreeRowInfo();
}

POINT centerOf(const guitest::TreeRowInfo& row) {
    return POINT{ static_cast<LONG>(row.x + row.w / 3), static_cast<LONG>(row.y + row.h / 2) };
}

// The band a row is drawn in: the last band above it.
std::string bandOf(guitest::App& app, const std::string& row) {
    std::string band;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        if (item.kind == "band") {
            band = item.text;
        } else if (item.kind == "row" && item.text == row) {
            return band;
        }
    }
    return std::string();
}

std::string status(guitest::App& app) {
    return unquoted(app.property("statusMessage", "text"));
}


// Focus on the canvas: a click in its empty bottom-right corner (selects nothing).
void focusCanvas(guitest::App& app) {
    const guitest::ScreenRect canvas = app.find(kCanvas);
    app.clickAt(POINT{ static_cast<LONG>(canvas.x + canvas.w - 12), static_cast<LONG>(canvas.y + canvas.h - 12) });
}

void showTab(guitest::App& app, const std::string& name) {
    auto shown = [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.selected && tab.text.rfind(name, 0) == 0) {
                return true;
            }
        }
        return false;
    };
    std::string all;
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        all += " [" + tab.text + (tab.selected ? " shown" : "") + "]";
        if (tab.text.rfind(name, 0) == 0 && !shown()) {
            app.clickAt(tab.center());
        }
    }
    if (!waitFor(std::chrono::seconds(5), shown)) {
        throw std::runtime_error("tab " + name + " not shown:" + all);
    }
}


const char* kHeader =
    "#pragma once\n"
    "#define FIRST(s) (s).shapeAt(0)\n"
    "class Path {\n"
    "public:\n"
    "    int size() const { return 0; }\n"
    "};\n"
    "class Shape {\n"
    "public:\n"
    "    Shape* shapeAt(int i);\n"
    "    int length() const;\n"
    "    Path path_;\n"
    "    int id_ = 0;\n"
    "};\n";
const char* kSource =
    "#include \"shape.h\"\n"
    "Shape* Shape::shapeAt(int i) { return i == id_ ? this : nullptr; }\n"
    "int Shape::length() const { return path_.size(); }\n";
const char* kUse =
    "#include \"shape.h\"\n"
    "int useIt(Shape& s) { return s.shapeAt(1) != nullptr ? 1 : 0; }\n"
    "int pathOf(Shape& s) { return s.path_.size(); }\n";
const char* kMacroUse = "#include \"shape.h\"\nint first(Shape& s) { return FIRST(s) != nullptr; }\n";

std::string useN(int n) {
    return "#include \"shape.h\"\nint use" + std::to_string(n) + "(Shape& s) { return s.shapeAt(" + std::to_string(n) + ") != nullptr; }\n";
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

class ProjectEditFixture {
public:
    explicit ProjectEditFixture(int extraUses = 0, bool macroUse = false) {
        folder_.write("compile_flags.txt", "-xc++\n-std=c++17\n");
        folder_.write("shape.h", kHeader);
        folder_.write("shape.cpp", kSource);
        folder_.write("use.cpp", kUse);
        if (macroUse) {
            folder_.write("first.cpp", kMacroUse);
        }
        for (int i = 1; i <= extraUses; ++i) {
            folder_.write("use" + std::to_string(i) + ".cpp", useN(i));
        }
    }
    TempFolder folder_;
};

// The app on the fixture's folder with Shape in a new diagram, once the index has its uses.
void openDiagram(guitest::App& app) {
    app.clickSegment("explorerModes", 1);
    if (!waitFor(std::chrono::seconds(60), [&]() { return !rowWith(app, "class Shape").text.empty(); })) {
        throw std::runtime_error("no class Shape row: " + app.tree(kTree, 40).raw());
    }
    app.chooseContextMenuItem(centerOf(rowWith(app, "class Shape")), "Show in New Diagram");
    if (!waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "shapeAt()").kind.empty(); })) {
        throw std::runtime_error("no shapeAt row:\n" + describe(app));
    }
    ::Sleep(2000);   // the index has the references once every use is in it
}

bool shown(guitest::App& app, const std::string& name) {
    return app.find(name).visible;
}

// A document's text as the app has it: its tab's, else the disk's.
std::string textNow(guitest::App& app, const TempFolder& folder, const std::string& name) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.text.rfind(name, 0) == 0) {
            showTab(app, name);
            return app.textOf("cppEditorText");
        }
    }
    return readFile(folder.project() / name);
}

void renameRow(guitest::App& app, const std::string& row, const std::wstring& to) {
    app.clickAt(itemWith(app, "row", row).center());
    app.key(VK_F2);
    if (!waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); })) {
        throw std::runtime_error("F2 showed no editor");
    }
    app.type(to);
    app.key(VK_RETURN);
}

}  // namespace

TEST(ProjectEditGui, RenameFromTheDiagramChangesThreeFilesAndOneUndoRestoresThem) {
    ProjectEditFixture fixture;
    const TempFolder& folder = fixture.folder_;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openDiagram(app);

    renameRow(app, "shapeAt()", L"cellAt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "row", "cellAt()").kind.empty(); }))
        << describe(app) << status(app);
    EXPECT_EQ(textNow(app, folder, "shape.h"), replaced(kHeader, "Shape* shapeAt(", "Shape* cellAt("));
    EXPECT_EQ(textNow(app, folder, "shape.cpp"), replaced(kSource, "Shape::shapeAt", "Shape::cellAt"));
    EXPECT_EQ(textNow(app, folder, "use.cpp"), replaced(kUse, "shapeAt", "cellAt"));
    EXPECT_EQ(readFile(folder.project() / "use.cpp"), kUse) << "never saved";

    // One Ctrl+Z on the diagram: all three back.
    showTab(app, "Shape.ctd");
    focusCanvas(app);
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "shapeAt()").kind.empty(); })) << describe(app) << status(app);
    EXPECT_EQ(textNow(app, folder, "shape.h"), kHeader);
    EXPECT_EQ(textNow(app, folder, "shape.cpp"), kSource);
    EXPECT_EQ(textNow(app, folder, "use.cpp"), kUse);
}

TEST(ProjectEditGui, AValueFieldMadeAPointerRewritesItsUses) {
    ProjectEditFixture fixture;
    const TempFolder& folder = fixture.folder_;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openDiagram(app);

    app.chooseContextMenuItem(itemWith(app, "row", "path_").center(), "Change Type");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); }));
    EXPECT_EQ(app.textOf("inlineEditText"), "Path");
    app.type(L"Path*");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return textNow(app, folder, "use.cpp").find("s.path_->size()") != std::string::npos; }))
        << status(app) << textNow(app, folder, "use.cpp");
    EXPECT_NE(textNow(app, folder, "shape.h").find("    Path* path_;\n"), std::string::npos);
    EXPECT_NE(textNow(app, folder, "shape.cpp").find("return path_->size();"), std::string::npos);
}

TEST(ProjectEditGui, ARenameTouchingAMacroBodyReportsIt) {
    ProjectEditFixture fixture(0, true);
    const TempFolder& folder = fixture.folder_;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openDiagram(app);

    renameRow(app, "shapeAt()", L"cellAt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "row", "cellAt()").kind.empty(); })) << describe(app) << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        return app.table("problemsTable").raw().find("not renamed: inside macro FIRST, first.cpp:2") != std::string::npos;
    })) << app.table("problemsTable").raw();
    EXPECT_NE(textNow(app, folder, "shape.h").find("(s).shapeAt(0)"), std::string::npos) << "the macro isn't changed";
}

TEST(ProjectEditGui, EightFilesThatArentOpenUseHiddenBuffersAndTheStrip) {
    ProjectEditFixture fixture(8);
    const TempFolder& folder = fixture.folder_;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openDiagram(app);
    auto tabCount = [&]() { return app.items("documentTabs").size(); };
    const std::size_t tabsBefore = tabCount();
    auto stripText = [&]() { return unquoted(app.property("classEditStripText", "text")); };

    // Renamed: no tabs, the strip says what changed.
    renameRow(app, "shapeAt()", L"cellAt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return shown(app, "classEditStrip"); })) << status(app);
    EXPECT_EQ(stripText(), "Rename shapeAt to cellAt: 11 files changed, unsaved");
    EXPECT_EQ(tabCount(), tabsBefore);
    EXPECT_EQ(readFile(folder.project() / "use5.cpp"), useN(5)) << "never saved";

    // The diagram follows once the index has read the files. Waited for, or the old row is still there after the Undo
    // below and goes away a moment later, when the rename arrives.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "cellAt()").kind.empty(); })) << describe(app);

    // Undo on the strip: every file back, the strip gone.
    app.click("classEditUndo");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !shown(app, "classEditStrip"); })) << stripText();
    // The row comes back once the index has read the restored files.
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "shapeAt()").kind.empty(); })) << describe(app);
    EXPECT_EQ(readFile(folder.project() / "use5.cpp"), useN(5));

    // Again, then Save all: written to disk.
    showTab(app, "Shape.ctd");
    renameRow(app, "shapeAt()", L"cellAt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return shown(app, "classEditStrip"); })) << status(app);
    app.click("classEditSaveAll");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return readFile(folder.project() / "use8.cpp") == replaced(useN(8), "shapeAt", "cellAt"); }))
        << status(app);
    for (int i = 1; i <= 8; ++i) {
        EXPECT_EQ(readFile(folder.project() / ("use" + std::to_string(i) + ".cpp")), replaced(useN(i), "shapeAt", "cellAt"));
    }
    EXPECT_EQ(readFile(folder.project() / "shape.cpp"), replaced(kSource, "Shape::shapeAt", "Shape::cellAt"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !shown(app, "classEditStrip"); })) << stripText();
    EXPECT_EQ(tabCount(), tabsBefore);
}

// Hidden buffers at scale (CL-3c follow-up): a rename touching 200 files that aren't open. Prints what it cost (time to
// the strip, the process's memory, handles, USER/GDI objects) and checks they come back after Undo.
TEST(ProjectEditGui, ARenameTouching200ClosedFilesAndWhatItCosts) {
    ProjectEditFixture fixture(200);
    const TempFolder& folder = fixture.folder_;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
    openDiagram(app);
    ::Sleep(8000);   // 200 more files for the index to read
    auto stripText = [&]() { return unquoted(app.property("classEditStripText", "text")); };
    auto print = [](const char* when, const guitest::App::ProcessUse& u) {
        std::printf("  %-14s private %7.1f MB  working set %7.1f MB  handles %5lu  USER %5lu  GDI %5lu\n", when,
                    u.privateBytes / 1048576.0, u.workingSet / 1048576.0, u.handles, u.userObjects, u.gdiObjects);
    };
    const guitest::App::ProcessUse before = app.processUse();
    print("before", before);

    const auto start = std::chrono::steady_clock::now();
    renameRow(app, "shapeAt()", L"cellAt");
    ASSERT_TRUE(waitFor(std::chrono::seconds(120), [&]() { return shown(app, "classEditStrip"); })) << status(app);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(stripText(), "Rename shapeAt to cellAt: 203 files changed, unsaved");
    ::Sleep(3000);   // the compile check and the index catch up
    const guitest::App::ProcessUse after = app.processUse();
    print("200 hidden", after);
    std::printf("  F2 + Enter to the strip: %.2f s; per hidden buffer: %.1f KB private, %.1f USER, %.1f GDI, %.1f handles\n", seconds,
                (static_cast<double>(after.privateBytes) - before.privateBytes) / 203.0 / 1024.0,
                (static_cast<double>(after.userObjects) - before.userObjects) / 203.0,
                (static_cast<double>(after.gdiObjects) - before.gdiObjects) / 203.0,
                (static_cast<double>(after.handles) - before.handles) / 203.0);

    app.click("classEditUndo");
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !shown(app, "classEditStrip"); })) << stripText();
    ::Sleep(3000);
    const guitest::App::ProcessUse undone = app.processUse();
    print("after undo", undone);
    EXPECT_LE(undone.userObjects, before.userObjects + 20) << "the hidden buffers' windows went with them";
    EXPECT_EQ(readFile(folder.project() / "use150.cpp"), useN(150));
}
