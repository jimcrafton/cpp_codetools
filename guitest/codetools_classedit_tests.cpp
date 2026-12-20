// GUI test of class edits (docs/class-view-plan.md §5.1, CL-3a exit test): a closed file opens in a background tab,
// one undo takes back every file, Ctrl+Z in one editor takes back only its file, and then the whole undo is refused.
// Nothing in the UI makes a class edit before CL-3b: --test-class-edit adds Edit > Apply Test Class Edit.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=ClassEdit*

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
        path_ = fs::temp_directory_path() / ("codetools_classedit_" + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path project() const { return path_ / "project"; }
    fs::path root() const { return path_; }
    void write(const fs::path& path, const std::string& text) const { std::ofstream(path, std::ios::binary) << text; }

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

// A json5 string: backslashes doubled (Windows paths).
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        out += c == '\\' ? std::string("\\\\") : std::string(1, c);
    }
    return out + "\"";
}

std::vector<guitest::DrawnItem> tabs(guitest::App& app) {
    return app.items("documentTabs");
}

std::string tabsText(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& tab : tabs(app)) {
        out += "  " + tab.text + (tab.selected ? " (shown)" : "") + "\n";
    }
    return out;
}

bool hasTab(guitest::App& app, const std::string& name) {
    for (const guitest::DrawnItem& tab : tabs(app)) {
        if (tab.text.rfind(name, 0) == 0) {
            return true;
        }
    }
    return false;
}

std::string shownTab(guitest::App& app) {
    for (const guitest::DrawnItem& tab : tabs(app)) {
        if (tab.selected) {
            return tab.text;
        }
    }
    return std::string();
}

std::string status(guitest::App& app) {
    return unquoted(app.property("statusMessage", "text"));
}

const char* kHeader = "class Shape {\npublic:\n    int area() const;\n};\n";
const char* kSource = "#include \"shape.h\"\nint Shape::area() const { return 1; }\n";
const char* kClosed = "// closed\nint x;\n";

}  // namespace

TEST(ClassEditGui, AClosedFileOpensBehindAndOneUndoTakesBackEveryFile) {
    TempFolder folder;
    const fs::path header = folder.project() / "shape.h";
    const fs::path source = folder.project() / "shape.cpp";
    const fs::path closed = folder.project() / "closed.cpp";
    folder.write(header, kHeader);
    folder.write(source, kSource);
    folder.write(closed, kClosed);
    folder.write(folder.project() / "compile_flags.txt", "-xc++\n-std=c++17\n");
    // The edit: a method declared in shape.h, the body changed in shape.cpp, `static` in closed.cpp (byte offsets).
    const std::string headerText = kHeader;
    const std::string sourceText = kSource;
    const fs::path editFile = folder.root() / "edit.json5";
    folder.write(editFile,
        "{ label: \"Add spin()\", checks: [], subjects: [], files: [\n"
        "  { path: " + quoted(header.string()) + ", edits: [ { offset: " + std::to_string(headerText.find("};")) +
        ", length: 0, text: \"    void spin();\\n\" } ] },\n"
        "  { path: " + quoted(source.string()) + ", edits: [ { offset: " + std::to_string(sourceText.find("1;")) +
        ", length: 1, text: \"2\" } ] },\n"
        "  { path: " + quoted(closed.string()) + ", edits: [ { offset: 10, length: 0, text: \"static \" } ] } ] }\n");

    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", (folder.root() / "session.json5").string(),
                                      "--no-mcp", "--test-class-edit", editFile.string() });
    app.clickSegment("explorerModes", 0);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !app.findRow("explorerTree", "shape.h").text.empty(); }));
    app.doubleClickRow("explorerTree", "shape.h");
    app.doubleClickRow("explorerTree", "shape.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("return 1") != std::string::npos; }))
        << tabsText(app);
    ASSERT_EQ(tabs(app).size(), 2u) << tabsText(app);

    // Applied: closed.cpp opens behind shape.cpp, which stays shown with its change; nothing is saved.
    app.chooseMenuItem("menuBar", "Edit", "Apply Test Class Edit");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return tabs(app).size() == 3; })) << tabsText(app) << status(app);
    EXPECT_TRUE(hasTab(app, "closed.cpp")) << tabsText(app);
    EXPECT_EQ(shownTab(app).rfind("shape.cpp", 0), 0u) << tabsText(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("return 2") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_EQ(readFile(closed), kClosed);
    EXPECT_EQ(readFile(header), kHeader);
    EXPECT_EQ(readFile(source), kSource);

    // The background tab is a working editor once shown.
    app.doubleClickRow("explorerTree", "closed.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return shownTab(app).rfind("closed.cpp", 0) == 0; })) << tabsText(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == "// closed\nstatic int x;\n"; }))
        << app.textOf("cppEditorText");

    // One undo: every file back, the tab it opened closed.
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return tabs(app).size() == 2; })) << tabsText(app) << status(app);
    EXPECT_FALSE(hasTab(app, "closed.cpp"));
    app.doubleClickRow("explorerTree", "shape.h");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == kHeader; })) << app.textOf("cppEditorText");
    app.doubleClickRow("explorerTree", "shape.cpp");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == kSource; })) << app.textOf("cppEditorText");
    EXPECT_EQ(readFile(closed), kClosed);

    // Again, then a hand edit in shape.cpp: the whole undo is refused, naming it.
    app.chooseMenuItem("menuBar", "Edit", "Apply Test Class Edit");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return tabs(app).size() == 3; })) << tabsText(app) << status(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("return 2") != std::string::npos; }));
    const std::string edited = app.textOf("cppEditorText");
    app.clickAt(app.textPoint("cppEditorText", 0));
    app.type(L"x");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == "x" + edited; })) << app.textOf("cppEditorText");
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return status(app).find("was not undone") != std::string::npos; })) << status(app);
    EXPECT_NE(status(app).find("shape.cpp"), std::string::npos) << status(app);
    EXPECT_EQ(status(app).find("shape.h"), std::string::npos) << status(app);
    EXPECT_EQ(tabs(app).size(), 3u) << "nothing undone: " << tabsText(app);

    // Ctrl+Z twice in shape.cpp's editor: the typing, then the edit's part there. That file now counts as undone, so the
    // whole undo takes back the rest. (Back into the editor first: the menu took the keyboard.)
    app.clickAt(app.textPoint("cppEditorText", 0));
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == edited; })) << app.textOf("cppEditorText");
    app.key('Z', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == kSource; })) << app.textOf("cppEditorText");
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return tabs(app).size() == 2; })) << tabsText(app) << status(app);
    EXPECT_FALSE(hasTab(app, "closed.cpp"));
    app.doubleClickRow("explorerTree", "shape.h");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText") == kHeader; })) << app.textOf("cppEditorText");
    EXPECT_EQ(readFile(header), kHeader) << "never saved";
    EXPECT_EQ(readFile(closed), kClosed);
}
