// GUI test of member edits (docs/class-view-plan.md §5.2, CL-3b exit test): shapeAt dragged to private in a diagram
// shows its errors on its row, in the editors and in Problems, and Ctrl+Z takes them away; the same drag in the Symbols
// view; a field dragged to public keeps its place with labels around it, and Shift-dragged it moves.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=MemberEdit*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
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
        path_ = fs::temp_directory_path() / ("codetools_memberedit_" + std::to_string(::GetTickCount64()));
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

bool problemsListShapeAt(guitest::App& app) {
    return app.table("problemsTable").raw().find("private in Shape") != std::string::npos;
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
    "class Shape {\n"
    "public:\n"
    "    Shape* shapeAt(int i);\n"
    "    int count_ = 0;\n"
    "    int last_ = 0;\n"
    "private:\n"
    "    int id_ = 0;\n"
    "    int seq_ = 0;\n"
    "    int tag_ = 0;\n"
    "};\n";
const char* kSource = "#include \"shape.h\"\nShape* Shape::shapeAt(int i) { return i == id_ ? this : nullptr; }\n";
const char* kUse =
    "#include \"shape.h\"\n"
    "int useIt(Shape& s) { return s.shapeAt(1) != nullptr ? 1 : 0; }\n"
    "int useTwo(Shape& s) { return s.shapeAt(2) != nullptr ? 2 : 0; }\n";

class MemberEditFixture {
public:
    MemberEditFixture() {
        folder_.write("compile_flags.txt", "-xc++\n-std=c++17\n");
        folder_.write("shape.h", kHeader);
        folder_.write("shape.cpp", kSource);
        folder_.write("use.cpp", kUse);
    }
    TempFolder folder_;
};

}  // namespace

TEST(MemberEditGui, AccessDragInADiagramAndInSymbols) {
    MemberEditFixture fixture;
    const fs::path header = fixture.folder_.project() / "shape.h";
    guitest::App app(CODETOOLS_EXE, { fixture.folder_.project().string(), "--session", fixture.folder_.session().string(), "--no-mcp" });

    // use.cpp open (its editor shows the errors), then Shape in a new diagram.
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !app.findRow(kTree, "use.cpp").text.empty(); }));
    app.doubleClickRow(kTree, "use.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("useTwo") != std::string::npos; }));
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !rowWith(app, "class Shape").text.empty(); })) << app.tree(kTree, 40).raw();
    app.chooseContextMenuItem(centerOf(rowWith(app, "class Shape")), "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "shapeAt()").kind.empty(); })) << describe(app);
    // The index has the references once both uses are in it.
    ::Sleep(1500);

    // Diagram: shapeAt onto private. Its row shows the two errors; so do use.cpp's editor and Problems.
    app.drag(itemWith(app, "row", "shapeAt()").center(), itemWith(app, "band", "private").center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "shapeAt()") == "private"; })) << describe(app) << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return itemWith(app, "row", "shapeAt()").detail.find("2 errors") != std::string::npos; }))
        << describe(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return problemsListShapeAt(app); })) << app.table("problemsTable").raw();
    EXPECT_EQ(readFile(header), kHeader) << "never saved";
    showTab(app, "use.cpp");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return unquoted(app.property("cppEditorStatusProblems", "text")).find("2 problems") != std::string::npos;
    })) << app.property("cppEditorStatusProblems", "text");

    // Ctrl+Z on the diagram: back in public, errors gone everywhere.
    showTab(app, "Shape.ctd");
    focusCanvas(app);
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "shapeAt()") == "public"; })) << describe(app) << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return itemWith(app, "row", "shapeAt()").detail.find("error") == std::string::npos && !problemsListShapeAt(app);
    })) << describe(app) << app.table("problemsTable").raw();

    // Symbols: the same drag, member row onto the private section.
    const guitest::TreeRowInfo shapeRow = rowWith(app, "class Shape");
    if (!shapeRow.expanded) {
        app.toggleRow(kTree, "class Shape");
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !rowWith(app, "shapeAt").text.empty() && !rowWith(app, "private").text.empty(); }))
        << app.tree(kTree, 40).raw();
    app.clickAt(centerOf(rowWith(app, "shapeAt")));
    app.dragAndDrop(centerOf(rowWith(app, "shapeAt")), centerOf(rowWith(app, "private")));
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "shapeAt()") == "private"; }))
        << app.tree(kTree, 40).raw() << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return problemsListShapeAt(app); })) << app.table("problemsTable").raw();
    app.clickAt(centerOf(rowWith(app, "class Shape")));
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "shapeAt()") == "public"; })) << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !problemsListShapeAt(app); })) << app.table("problemsTable").raw();
    EXPECT_EQ(readFile(header), kHeader);
}

TEST(MemberEditGui, AFieldKeepsItsPlaceOrShiftMovesIt) {
    MemberEditFixture fixture;
    guitest::App app(CODETOOLS_EXE, { fixture.folder_.project().string(), "--session", fixture.folder_.session().string(), "--no-mcp" });
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return !rowWith(app, "class Shape").text.empty(); })) << app.tree(kTree, 40).raw();
    app.chooseContextMenuItem(centerOf(rowWith(app, "class Shape")), "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "seq_").kind.empty(); })) << describe(app);

    // shape.h as the edit left it: its tab (opened by the edit, closed by its undo), else the disk.
    auto headerText = [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.text.rfind("shape.h", 0) == 0) {
                showTab(app, "shape.h");
                return app.textOf("cppEditorText");
            }
        }
        return readFile(fixture.folder_.project() / "shape.h");
    };
    auto backToDiagram = [&]() {
        showTab(app, "Shape.ctd");
        focusCanvas(app);
    };

    // Dropped on public: in place, labels around it.
    app.drag(itemWith(app, "row", "seq_").center(), itemWith(app, "band", "public").center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "seq_") == "public"; })) << describe(app) << status(app);
    const std::string kept =
        "private:\n"
        "    int id_ = 0;\n"
        "public:\n"
        "    int seq_ = 0;\n"
        "private:\n"
        "    int tag_ = 0;\n";
    EXPECT_NE(headerText().find(kept), std::string::npos) << app.textOf("cppEditorText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").raw().find("public") != std::string::npos; }))
        << "the data-member note: " << app.table("problemsTable").raw() << status(app);
    backToDiagram();
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "seq_") == "private"; })) << describe(app) << status(app);
    EXPECT_EQ(headerText(), kHeader);

    // Shift-dropped: it moves to the end of public.
    backToDiagram();
    app.drag(itemWith(app, "row", "seq_").center(), itemWith(app, "band", "public").center(), true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "seq_") == "public"; })) << describe(app) << status(app);
    const std::string moved =
        "    int last_ = 0;\n"
        "    int seq_ = 0;\n"
        "private:\n"
        "    int id_ = 0;\n"
        "    int tag_ = 0;\n";
    EXPECT_NE(headerText().find(moved), std::string::npos) << app.textOf("cppEditorText");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").raw().find("layout") != std::string::npos; }))
        << "the layout note: " << app.table("problemsTable").raw();
    backToDiagram();
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return bandOf(app, "seq_") == "private"; })) << describe(app) << status(app);
    EXPECT_EQ(headerText(), kHeader);
    EXPECT_EQ(readFile(fixture.folder_.project() / "shape.h"), kHeader) << "never saved";
}
