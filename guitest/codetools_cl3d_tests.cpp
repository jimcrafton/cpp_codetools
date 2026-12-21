// GUI test of CL-3d on the diagram (docs/class-view-plan.md, CL-3d exit test): Add Class, a name, Enter (the files and
// the CMake line written); <> makes it a template (header only, the .cpp out of the build); a method from the band's +;
// a parameter's type changed to the template parameter from the list, a parameter renamed, one added with a default,
// one removed, the method made a member template. The header matches a golden text, and Ctrl+Z steps back through
// each edit. A tiny CMake project, configured for real first.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=Cl3dGui*

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* kBoxHeader = "#pragma once\n\nnamespace geo {\n\nclass Box {\npublic:\n    int get() const;\n};\n\n}  // namespace geo\n";
const char* kBoxSource = "#include \"box.h\"\n\nnamespace geo {\n\nint Box::get() const\n{\n    return 1;\n}\n\n}  // namespace geo\n";
const char* kCMake = "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    box.cpp)\n";

class Cl3dProject {
public:
    Cl3dProject() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_cl3d_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
        write("CMakeLists.txt", kCMake);
        write("box.h", kBoxHeader);
        write("box.cpp", kBoxSource);
        write("compile_flags.txt", "-xc++\n-std=c++17\n");
        // Configured before the app opens, with CMake's file API asked for: the app reads the targets from the reply.
        const fs::path query = project() / "out" / "ninja-debug" / ".cmake" / "api" / "v1" / "query";
        fs::create_directories(query);
        std::ofstream(query / "codemodel-v2");
        const std::string command = "cmd /c \"\"C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat\" >nul 2>nul && cd /d \"" +
                                    project().string() + "\" && cmake --preset ninja-debug >nul 2>nul\"";
        configured_ = std::system(command.c_str()) == 0;
    }
    ~Cl3dProject() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    bool configured() const { return configured_; }
    fs::path project() const { return root_ / "project"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::vector<std::string> arguments() const { return { project().string(), "--session", (root_ / "session.json5").string(), "--no-mcp" }; }

private:
    fs::path root_;
    bool configured_ = false;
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

std::string describe(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        out += "  " + item.kind + ": " + item.text + (item.detail.empty() ? "" : " [" + item.detail + "]") +
               (item.parent.empty() ? "" : " in " + item.parent) + "\n";
    }
    return out;
}

guitest::DrawnItem itemWith(guitest::App& app, const std::string& kind, const std::string& text, const std::string& detail = std::string(),
                            const std::string& parent = std::string()) {
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        if (item.kind == kind && item.text == text && (detail.empty() || item.detail == detail) && (parent.empty() || item.parent == parent)) {
            return item;
        }
    }
    return guitest::DrawnItem();
}

std::string status(guitest::App& app) {
    std::string out = unquoted(app.property("statusMessage", "text"));
    try {
        if (app.find("inlineEditError").visible) {
            out += "\nin-place editor: " + unquoted(app.property("inlineEditError", "text"));
        }
    } catch (const std::exception&) {
    }
    return out + "\n";
}

bool shown(guitest::App& app, const std::string& name) {
    return app.find(name).visible;
}

void showTab(guitest::App& app, const std::string& name) {
    auto isShown = [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.selected && tab.text.rfind(name, 0) == 0) {
                return true;
            }
        }
        return false;
    };
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.text.rfind(name, 0) == 0 && !isShown()) {
            app.clickAt(tab.center());
        }
    }
    if (!waitFor(std::chrono::seconds(5), isShown)) {
        throw std::runtime_error("tab " + name + " not shown");
    }
}

bool hasTab(guitest::App& app, const std::string& name) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.text.rfind(name, 0) == 0) {
            return true;
        }
    }
    return false;
}

// The header as its tab has it, then back to the diagram.
std::string headerNow(guitest::App& app) {
    showTab(app, "widget.h");
    const std::string text = app.textOf("cppEditorText");
    showTab(app, "Box.ctd");
    return text;
}

void focusCanvas(guitest::App& app) {
    const guitest::ScreenRect canvas = app.find(kCanvas);
    app.clickAt(POINT{ static_cast<LONG>(canvas.x + canvas.w - 12), static_cast<LONG>(canvas.y + canvas.h - 12) });
}

// Ctrl+S in each named tab (the edit opened them behind), then back to the diagram.
void saveTabs(guitest::App& app, const std::vector<std::string>& names) {
    for (const std::string& name : names) {
        showTab(app, name);
        app.key('S', true);
        ::Sleep(300);
    }
    showTab(app, "Box.ctd");
}

void clickSpot(guitest::App& app, const std::string& word, const std::string& detail, const std::string& parent = "geo::Widget") {
    const guitest::DrawnItem spot = itemWith(app, "spot", word, detail, parent);
    if (spot.kind.empty()) {
        throw std::runtime_error("no " + word + " [" + detail + "]:\n" + describe(app));
    }
    app.clickAt(spot.center(), true, false);
}

void typeInline(guitest::App& app, const std::wstring& text) {
    if (!waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); })) {
        throw std::runtime_error("no in-place editor");
    }
    app.key('A', true);
    app.type(text);
    app.key(VK_RETURN);
}

// A click on the row's name (its type is a spot of its own).
void selectRow(guitest::App& app, const std::string& row) {
    const guitest::DrawnItem item = itemWith(app, "row", row);
    if (item.kind.empty()) {
        throw std::runtime_error("no row " + row + ":\n" + describe(app));
    }
    app.clickAt(POINT{ static_cast<LONG>(item.x + 30), static_cast<LONG>(item.y + item.h / 2) });
}

bool rowDetail(guitest::App& app, const std::string& row, const std::string& needle) {
    const guitest::DrawnItem item = itemWith(app, "row", row);
    return !item.kind.empty() && item.detail.find(needle) != std::string::npos;
}

// Add Method on a template with no definitions after the class: the body goes in the class (item 1).
const char* kGolden =
    "#pragma once\n"
    "\n"
    "namespace geo {\n"
    "\n"
    "template <typename T>\n"
    "class Widget {\n"
    "public:\n"
    "    template <typename U>\n"
    "    void put(T value, double scale = 1.0) {}\n"
    "};\n"
    "\n"
    "}  // namespace geo\n";

}  // namespace

TEST(Cl3dGui, AddClassTemplatesAndParametersFromTheDiagramAndCtrlZStepsBack) {
    Cl3dProject project;
    ASSERT_TRUE(project.configured()) << "cmake --preset ninja-debug failed";
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { app.findRow(kTree, "namespace geo"); return true; })) << app.tree(kTree, 40).raw();
    app.toggleRow(kTree, "namespace geo");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow(kTree, "class Box"); return true; })) << app.tree(kTree, 40).raw();
    app.chooseContextMenuItem([&]() {
        const guitest::TreeRowInfo row = app.findRow(kTree, "class Box");
        return POINT{ static_cast<LONG>(row.x + row.w / 3), static_cast<LONG>(row.y + row.h / 2) };
    }(), "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "get()").kind.empty(); })) << describe(app);
    std::vector<std::string> headers;   // after each edit, for the steps back

    // Add Class: a dashed box with its name selected; typed, Enter: the files (unsaved tabs) and the CMake line.
    app.click("addClassButton");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !itemWith(app, "draft", "geo").kind.empty(); })) << describe(app);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); }));
    EXPECT_EQ(app.textOf("inlineEditText"), "NewClass");
    app.type(L"Widget");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return hasTab(app, "widget.h") && hasTab(app, "widget.cpp"); })) << status(app);
    EXPECT_FALSE(fs::exists(project.project() / "widget.h")) << "unsaved";
    saveTabs(app, { "widget.h", "widget.cpp", "CMakeLists.txt" });
    EXPECT_EQ(readFile(project.project() / "CMakeLists.txt"),
              "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(geo STATIC\n    box.cpp\n    widget.cpp)\n");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "spot", "template button", "", "geo::Widget").kind.empty(); }))
        << "the box fills in once the index reads the new header\n" << describe(app);
    headers.push_back(headerNow(app));
    EXPECT_EQ(headers.back(), "#pragma once\n\nnamespace geo {\n\nclass Widget {\npublic:\n};\n\n}  // namespace geo\n");

    // <>: Add type parameter. Header only: the .cpp leaves the build and the disk.
    clickSpot(app, "template button", "");
    app.choosePopupItem("Add type parameter");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !hasTab(app, "widget.cpp"); })) << status(app);
    saveTabs(app, { "CMakeLists.txt" });
    EXPECT_FALSE(fs::exists(project.project() / "widget.cpp"));
    EXPECT_EQ(readFile(project.project() / "CMakeLists.txt"), kCMake);
    // The new parameter's name is selected for typing: kept as T.
    if (waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); })) {
        app.key(VK_ESCAPE);
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "spot", "template parameter", "T").kind.empty(); })) << describe(app);
    headers.push_back(headerNow(app));

    // A method from the band's +.
    const guitest::DrawnItem band = itemWith(app, "band", "public", "", "geo::Widget");
    ASSERT_FALSE(band.kind.empty()) << describe(app);
    app.clickAt(POINT{ static_cast<LONG>(band.x + band.w - 8), static_cast<LONG>(band.y + band.h / 2) }, true, false);
    app.choosePopupItem("Add Method...", false);
    ::Sleep(1000);
    app.type(L"void put(int item, int count)");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "row", "put()").kind.empty(); })) << describe(app) << status(app);
    headers.push_back(headerNow(app));

    // Selected: its parameters as chips. The first's type from the list: T, offered first.
    selectRow(app, "put()");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !itemWith(app, "spot", "parameter type", "int").kind.empty(); })) << describe(app);
    clickSpot(app, "parameter type", "int");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditCompletions"); }));
    app.key(VK_DOWN);
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return headerNow(app).find("void put(T item, int count)") != std::string::npos; }))
        << status(app) << headerNow(app);
    headers.push_back(headerNow(app));

    // Rename a parameter.
    selectRow(app, "put()");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "spot", "parameter name", "item").kind.empty(); })) << describe(app);
    clickSpot(app, "parameter name", "item");
    typeInline(app, L"value");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return headerNow(app).find("void put(T value, int count)") != std::string::npos; }))
        << status(app) << headerNow(app);
    headers.push_back(headerNow(app));

    // Add one with a default.
    selectRow(app, "put()");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "spot", "add parameter", "").kind.empty(); })) << describe(app);
    clickSpot(app, "add parameter", "");
    typeInline(app, L"double scale = 1.0");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        return headerNow(app).find("void put(T value, int count, double scale = 1.0)") != std::string::npos;
    })) << status(app) << headerNow(app);
    headers.push_back(headerNow(app));

    // Remove one: count's x.
    selectRow(app, "put()");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "spot", "parameter name", "count").kind.empty(); })) << describe(app);
    {
        const guitest::DrawnItem count = itemWith(app, "spot", "parameter name", "count");
        guitest::DrawnItem remove;
        for (const guitest::DrawnItem& item : app.items(kCanvas)) {
            if (item.kind == "spot" && item.text == "remove parameter" && item.x > count.x && (remove.kind.empty() || item.x < remove.x)) {
                remove = item;
            }
        }
        ASSERT_FALSE(remove.kind.empty()) << describe(app);
        app.clickAt(remove.center(), true, false);
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return headerNow(app).find("void put(T value, double scale = 1.0)") != std::string::npos; }))
        << status(app) << headerNow(app);
    headers.push_back(headerNow(app));

    // The method's <>: a member template.
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !itemWith(app, "spot", "member template", "").kind.empty(); })) << describe(app);
    clickSpot(app, "member template", "");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return headerNow(app).find("template <typename U>") != std::string::npos; }))
        << status(app) << headerNow(app);
    headers.push_back(headerNow(app));
    EXPECT_EQ(headers.back(), kGolden);

    // The return type: a click on the selected row's type edits it in place (Escape: nothing written).
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !itemWith(app, "row", "put<U>()").kind.empty(); })) << describe(app);
    selectRow(app, "put<U>()");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !itemWith(app, "spot", "type", "", "geo::Widget").kind.empty(); })) << describe(app);
    {
        guitest::DrawnItem type;
        for (const guitest::DrawnItem& item : app.items(kCanvas)) {
            if (item.kind == "spot" && item.text == "type" && item.parent == "geo::Widget") {
                type = item;
            }
        }
        app.clickAt(type.center());
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return shown(app, "inlineEditText"); })) << describe(app);
    EXPECT_EQ(app.textOf("inlineEditText"), "void");
    app.key(VK_ESCAPE);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !shown(app, "inlineEditText"); }));

    // Ctrl+Z on the diagram: each edit back in turn, then the class itself.
    for (std::size_t i = headers.size() - 1; i > 0; --i) {
        focusCanvas(app);
        app.key('Z', true);
        const std::string wanted = headers[i - 1];
        EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return headerNow(app) == wanted; })) << "step " << i << ":\n" << headerNow(app);
    }
    focusCanvas(app);
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !hasTab(app, "widget.h"); })) << status(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !fs::exists(project.project() / "widget.h"); }));
}
