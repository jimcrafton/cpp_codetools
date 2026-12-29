// Go to Symbol (Ctrl+Shift+O, Ctrl+T), Go to File (Ctrl+P), Find in Files (Ctrl+Shift+F) and Replace in Files
// (docs/feature-roadmap.md rows 24 and 25). GoToMcp needs no mouse or keyboard: workspace_symbols and search_files over the
// IDE's MCP pipe. Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=GoTo*:FindInFiles*

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* kHeader =
    "#pragma once\n"
    "class Shape {\n"
    "public:\n"
    "    int area() const;\n"
    "    int size_ = 1;\n"
    "};\n";
const char* kSource =
    "#include \"shape.h\"\n"
    "int Shape::area() const { return size_ * size_; }\n";
const char* kUse =
    "#include \"shape.h\"\n"
    "int twice(const Shape& s) { return s.area() + s.area(); }\n";

const char* kShapes =
    "module shapes, 1.0.0\n"
    "{\n"
    "    interface {\n"
    "        class Shape {\n"
    "            public {\n"
    "                size: int32 := 1;\n"
    "            }\n"
    "            msg area -> int32 { return size * size; }\n"
    "        }\n"
    "    }\n"
    "}\n";
const char* kApp =
    "program app, 1.0.0\n"
    "import shapes, 1.0;\n"
    "{\n"
    "    msg main: (args: array) -> int32 { s: Shape; return s area; }\n"
    "}\n";

class Folder {
public:
    Folder() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_goto_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path root() const { return root_; }
    fs::path file(const std::string& name) const { return project() / name; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    void writeCpp() const {
        write("compile_flags.txt", "-xc++\n-std=c++17\n");
        write("shape.h", kHeader);
        write("shape.cpp", kSource);
        write("use.cpp", kUse);
        settings("standard");
    }
    void writeBob() const {
        write("shapes.bob", kShapes);
        write("app.bob", kApp);
        settings("standard");
    }
    void settings(const std::string& policy) const {
        std::ofstream(root_ / "settings.json5", std::ios::binary)
            << "{ mcp: { policy: \"" << policy << "\" }, bob: { root: \"" << fs::path(BOB_TEST_ROOT).generic_string() << "\" } }";
    }
    std::vector<std::string> arguments(const std::string& pipe = {}) const {
        std::vector<std::string> out{ project().string(), "--session", (root_ / "session.json5").string(), "--settings",
                                      (root_ / "settings.json5").string() };
        if (pipe.empty()) {
            out.push_back("--no-mcp");
        } else {
            out.push_back("--mcp-pipe");
            out.push_back(pipe);
        }
        return out;
    }

private:
    fs::path root_;
};

bool haveBob() {
    return fs::exists(fs::path(BOB_TEST_ROOT) / "CMakeLists.txt");
}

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

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

std::string json(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        out += c == '\\' || c == '"' ? std::string("\\") + c : std::string(1, c);
    }
    return out + "\"";
}

std::string pipeName() {
    return "\\\\.\\pipe\\codetools-guitest-goto-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64());
}

std::string text(const mcp::JsonReply& reply) {
    return mcp::toJsonText(reply);
}

std::string document(guitest::McpClient& client, const fs::path& file) {
    return text(client.call("read_document", "{\"path\":" + json(file.string()) + "}"));
}

std::string status(guitest::App& app) {
    return app.property("statusMessage", "text");
}

std::string state(guitest::App& app) {
    std::string out = "status: " + status(app) + "\noutput: " + app.textOf("outputText") + "\n";
    for (const guitest::DrawnItem& row : app.items("referencesPanelView")) {
        out += "  " + row.kind + ": " + row.text + (row.selected ? " *" : "") + "\n";
    }
    return out;
}

std::string shownTab(guitest::App& app) {
    for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
        if (tab.selected) {
            return tab.text;
        }
    }
    return std::string();
}

// The file in a tab, its text there and colored.
void open(guitest::App& app, const std::string& name, const std::string& has) {
    app.clickSegment("explorerModes", 0);   // Files
    if (!waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", name); return true; })) {
        throw std::runtime_error("no row " + name);
    }
    app.doubleClickRow("explorerTree", name);
    if (!waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find(has) != std::string::npos; })) {
        throw std::runtime_error(name + " didn't open");
    }
    ::Sleep(1000);   // laid out and colored
}

// The caret into the text `at` finds, `plus` characters on.
void caretAt(guitest::App& app, const std::string& at, std::size_t plus) {
    app.clickAt(app.textPoint("cppEditorText", app.textOf("cppEditorText").find(at) + plus));
}

std::vector<guitest::DrawnItem> uses(guitest::App& app) {
    std::vector<guitest::DrawnItem> out;
    for (const guitest::DrawnItem& row : app.items("referencesPanelView")) {
        if (row.kind != "file") {
            out.push_back(row);
        }
    }
    return out;
}


// The rows of the quick pick, "" when it isn't open.
std::string picks(guitest::App& app) {
    std::string out;
    try {
        for (const guitest::DrawnItem& row : app.items("quickPickList")) {
            out += row.text + " (" + row.kind + ", " + row.detail + ")" + (row.selected ? " *" : "") + "\n";
        }
    } catch (const std::exception&) {
        return std::string();
    }
    return out;
}

bool pickShows(guitest::App& app, const std::string& what, std::chrono::seconds timeout = std::chrono::seconds(20)) {
    return waitFor(timeout, [&]() { return picks(app).find(what) != std::string::npos; });
}

bool pickGone(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() { return !app.popupOpen() && app.mainWindowIsForeground(); });
}

bool boxShown(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.find("renameBox").visible; });
}

// Many functions, so that a symbol far down is out of sight.
std::string longSource() {
    std::string out = "struct Box { int width(); };\n";
    for (int i = 0; i < 300; ++i) {
        out += "int filler" + std::to_string(i) + "() { return " + std::to_string(i) + "; }\n";
    }
    return out + "int Box::width() { return 7; }\n";
}

bool has(const std::string& text, const std::string& what) {
    return text.find(what) != std::string::npos;
}

// The box shown, `what` in it, and Enter: the list has `count` matches when done.
bool findInFiles(guitest::App& app, const std::wstring& what, std::size_t count) {
    app.key('F', true, true);
    if (!waitFor(std::chrono::seconds(10), [&]() { return app.focusedName() == "findInFilesText"; })) {
        return false;
    }
    app.key('A', true);
    app.type(what);
    app.key(VK_RETURN);
    return waitFor(std::chrono::seconds(20), [&]() { return uses(app).size() == count && has(app.property("referencesSummary", "text"), "searched"); });
}

}  // namespace

TEST(GoToMcp, FindsSymbolsAndTextInTheFolder) {
    Folder folder;
    folder.writeCpp();
    fs::create_directories(folder.project() / "build");
    folder.write("build/made.h", "int area_made;\n");
    folder.write("blob.bin", std::string("area\0area", 9));
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string found;
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        found = text(client.call("workspace_symbols", R"({"query":"shar"})"));
        return has(found, "\"name\":\"Shape::area\"") && has(found, "shape.cpp");
    })) << found;
    EXPECT_TRUE(has(found, "\"count\":1,")) << "the declaration and the definition are one: " << found;
    EXPECT_TRUE(has(found, "\"kind\":\"method\"")) << found;

    found = text(client.call("search_files", R"({"text":"area"})"));
    EXPECT_TRUE(has(found, "\"count\":4,")) << found;
    EXPECT_TRUE(has(found, "\"files\":3,")) << found;
    EXPECT_FALSE(has(found, "made.h")) << found;
    EXPECT_TRUE(has(found, "1 binary")) << found;
    // An open document's unsaved text, not the disk's.
    const std::string edited = text(client.call("edit_document", "{\"path\":" + json(folder.file("use.cpp").string()) +
                                                                     R"x(,"oldText":"s.area() + s.area()","newText":"s.area()"})x"));
    ASSERT_TRUE(has(edited, "\"ok\":true")) << edited;
    found = text(client.call("search_files", R"({"text":"area"})"));
    EXPECT_TRUE(has(found, "\"count\":3,")) << found;
    found = text(client.call("search_files", R"({"text":"s\\.ar\\w+","regex":true,"files":"*.cpp; !shape*"})"));
    EXPECT_TRUE(has(found, "\"count\":1,")) << found;
    found = text(client.call("search_files", R"({"text":"a","maxResults":2})"));
    EXPECT_TRUE(has(found, "\"truncated\":true")) << found;
    EXPECT_TRUE(has(text(client.call("search_files", R"({"text":"(","regex":true})")), "\"ok\":false"));
    EXPECT_TRUE(has(text(client.call("search_files", R"({"text":""})")), "\"ok\":false"));
}

TEST(GoToMcp, FindsABobMessageByItsName) {
    if (!haveBob()) {
        GTEST_SKIP() << "no bob under " << BOB_TEST_ROOT;
    }
    Folder folder;
    folder.writeBob();
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string found;
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        found = text(client.call("workspace_symbols", R"({"query":"area"})"));
        return has(found, "Shape>>area");
    })) << found;
    EXPECT_TRUE(has(found, "\"kind\":\"message\"")) << found;
    EXPECT_TRUE(has(found, "shapes.bob")) << found;
}

TEST(GoToGui, CtrlShiftOListsTheFilesSymbolsPreviewsAndJumps) {
    Folder folder;
    folder.writeCpp();
    folder.write("long.cpp", longSource());
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "long.cpp", "filler0");
    caretAt(app, "struct Box", 2);
    app.key('O', true, true);
    ASSERT_TRUE(pickShows(app, "Box (struct, 1)")) << picks(app) << state(app);
    EXPECT_TRUE(app.popupIsForeground());
    app.type(L"bxwid");
    ASSERT_TRUE(pickShows(app, "Box::width (method, ")) << picks(app);
    app.key(VK_DOWN);   // the definition, at the end: shown, the caret stays
    ASSERT_TRUE(has(picks(app), "Box::width (method, 302) *")) << picks(app);
    EXPECT_EQ(app.caret("cppEditorText").number("line"), 1);
    const LONG shownAt = app.textPoint("cppEditorText", longSource().rfind("int Box")).y;
    const guitest::ScreenRect view = app.find("cppEditorText");
    EXPECT_TRUE(shownAt >= view.y && shownAt <= view.y + view.h) << shownAt;

    app.key(VK_ESCAPE);
    ASSERT_TRUE(pickGone(app));
    EXPECT_EQ(app.caret("cppEditorText").number("line"), 1);
    const LONG back = app.textPoint("cppEditorText", 0).y;
    EXPECT_TRUE(back >= view.y - 5 && back <= view.y + 60) << "scrolled back: " << back;

    app.type(L"zq");   // the editor has the keyboard again
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText").find("zq") == 2; })) << app.focusedName();
    app.key(VK_BACK);
    app.key(VK_BACK);

    app.key('O', true, true);
    ASSERT_TRUE(pickShows(app, "Box (struct, 1)")) << picks(app);
    app.type(L"filler250");
    ASSERT_TRUE(pickShows(app, "filler250 (function, 252) *")) << picks(app);
    app.key(VK_RETURN);
    ASSERT_TRUE(pickGone(app));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.caret("cppEditorText").number("line") == 252; }))
        << app.caret("cppEditorText").raw();
}

TEST(GoToGui, CtrlTFindsACppMemberInAnotherFile) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        app.key('T', true);
        app.type(L"sharea");
        const bool there = pickShows(app, "Shape::area (method, shape.cpp:2) *", std::chrono::seconds(4));
        if (!there) {
            app.key(VK_ESCAPE);
        }
        return there;
    })) << picks(app) << state(app);
    app.key(VK_RETURN);
    ASSERT_TRUE(pickGone(app));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(shownTab(app), "shape.cpp"); })) << shownTab(app);
    EXPECT_EQ(app.caret("cppEditorText").number("line"), 2);
    app.type(L"zq");   // and it has the keyboard
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.textOf("cppEditorText"), "Shape::zqarea"); })) << app.textOf("cppEditorText");
}

TEST(GoToGui, CtrlTFindsABobMessageInAnotherFile) {
    if (!haveBob()) {
        GTEST_SKIP() << "no bob under " << BOB_TEST_ROOT;
    }
    Folder folder;
    folder.writeBob();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "app.bob", "program app");
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        app.key('T', true);
        app.type(L"area");
        const bool there = pickShows(app, "Shape>>area (message, shapes.bob:8) *", std::chrono::seconds(4));
        if (!there) {
            app.key(VK_ESCAPE);
        }
        return there;
    })) << picks(app) << state(app);
    app.key(VK_RETURN);
    ASSERT_TRUE(pickGone(app));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(shownTab(app), "shapes.bob"); })) << shownTab(app);
}

TEST(GoToGui, CtrlPOpensAFileByPartOfItsName) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    app.key('P', true);
    ASSERT_TRUE(pickShows(app, "shape.cpp (file, )")) << picks(app);
    app.type(L"shh");
    ASSERT_TRUE(pickShows(app, "shape.h (file, ) *")) << picks(app);
    app.key(VK_RETURN);
    ASSERT_TRUE(pickGone(app));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(shownTab(app), "shape.h"); })) << shownTab(app);
}

TEST(GoToGui, CtrlShiftPRunsACommandAndListsTheLastOneFirst) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    caretAt(app, "s.area()", 4);
    app.key('P', true, true);
    ASSERT_TRUE(pickShows(app, "Build: Build (, Ctrl+Shift+B)")) << picks(app);
    EXPECT_FALSE(has(picks(app), "Command Palette")) << picks(app);
    app.type(L"debugstepover");   // nothing is being debugged
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return picks(app).empty(); })) << picks(app);
    app.key('A', true);
    app.type(L"findall");
    ASSERT_TRUE(pickShows(app, "Edit: Find All References (, Shift+F12) *")) << picks(app);
    app.key(VK_RETURN);
    ASSERT_TRUE(pickGone(app));
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(app.property("referencesSummary", "text"), "uses of area in 3 files"); })) << state(app);
    app.key('P', true, true);
    ASSERT_TRUE(pickShows(app, "Edit: Find All References (, Shift+F12) *")) << picks(app);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(pickGone(app));
    // Rename needs the text to have the keyboard, as it does again.
    app.key('P', true, true);
    app.type(L"editrename");
    ASSERT_TRUE(pickShows(app, "Edit: Rename (, F2) *")) << picks(app);
    app.key(VK_RETURN);
    EXPECT_TRUE(boxShown(app)) << state(app);
}

TEST(FindInFilesGui, FindsUnsavedTextTooStepsThroughItAndTakesARegularExpression) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    caretAt(app, "#include", 0);
    app.type(L"// size_ too\n");
    ASSERT_TRUE(findInFiles(app, L"size_", 4)) << state(app);
    EXPECT_TRUE(has(app.property("referencesSummary", "text"), "size_\\\" in 3 files")) << app.property("referencesSummary", "text");
    EXPECT_FALSE(has(readFile(folder.file("use.cpp")), "size_")) << "only in the editor";
    app.key(VK_F8);
    app.key(VK_F8);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(status(app), "2 of 4"); })) << status(app);
    app.key(VK_F8, false, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(status(app), "1 of 4"); })) << status(app);

    app.key('F', true, true);
    app.click("findInFilesRegex");
    ASSERT_TRUE(findInFiles(app, L"s\\.a\\w+\\(\\)", 2)) << state(app);
    // Not a regular expression: said, and the list stays.
    app.key('F', true, true);
    app.key('A', true);
    app.type(L"(");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.property("findInFilesHint", "text").size() > 2; }));
    EXPECT_EQ(uses(app).size(), 2u);
    app.key(VK_ESCAPE);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("findInFilesBar").visible; }));
    app.type(L"zq");   // the editor has the keyboard again
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.textOf("cppEditorText"), "zq"); })) << app.focusedName();
}

TEST(FindInFilesGui, ReplaceAllIsOneUndoStepAndShiftEnterListsItFirst) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    ASSERT_TRUE(findInFiles(app, L"area", 4)) << state(app);
    app.click("findInFilesWith");
    app.type(L"extent");
    app.key(VK_RETURN, false, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.property("referencesSummary", "text"), "4 changes: "); })) << state(app);
    EXPECT_TRUE(has(app.textOf("cppEditorText"), "s.area()")) << "nothing changed yet";
    app.click("referencesApply");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("cppEditorText"), "s.extent() + s.extent()"); })) << state(app);
    EXPECT_EQ(readFile(folder.file("use.cpp")), kUse) << "not saved";
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    EXPECT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("cppEditorText"), "s.area() + s.area()"); })) << state(app);

    // At once, with Enter; the closed files change too.
    app.click("findInFilesWith");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.property("findInFilesHint", "text"), "4 replaced in 3 files"); })) << state(app);
    EXPECT_TRUE(findInFiles(app, L"extent", 4)) << state(app);
}

// ---- timings (docs/benchmarks.md, "Find in Files"): a Release build, CODETOOLS_SEARCH_FOLDER a big folder nobody needs ----

namespace {

double millisecondsOf(const std::function<void()>& what) {
    const auto start = std::chrono::steady_clock::now();
    what();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string spread(std::vector<double> times) {
    std::sort(times.begin(), times.end());
    char out[120];
    std::snprintf(out, sizeof(out), "median %.1f  p95 %.1f  worst %.1f ms", times[times.size() / 2], times[times.size() * 95 / 100], times.back());
    return out;
}

std::string bigFolder() {
    char value[MAX_PATH] = {};
    return ::GetEnvironmentVariableA("CODETOOLS_SEARCH_FOLDER", value, MAX_PATH) > 0 ? value : "";
}

}  // namespace

TEST(GoToMcp, DISABLED_TimesSearchingABigFolder) {
    if (bigFolder().empty()) {
        GTEST_SKIP() << "CODETOOLS_SEARCH_FOLDER isn't set";
    }
    Folder folder;
    folder.settings("standard");
    const std::string pipe = pipeName();
    std::vector<std::string> arguments = folder.arguments(pipe);
    arguments[0] = bigFolder();
    guitest::App app(CODETOOLS_EXE, arguments);
    guitest::McpClient client(pipe);
    ::Sleep(5000);
    for (const char* search : { R"({"text":"qqnowhere"})", R"({"text":"qqnowhere"})", R"({"text":"return","matchCase":true})",
                                R"({"text":"\\bget[A-Z]\\w+\\(","regex":true})" }) {
        std::string found;
        const double time = millisecondsOf([&]() { found = text(client.call("search_files", search)); });
        const std::size_t matches = found.find("\"matches\":");
        const std::size_t end = found.find("],", matches);
        std::printf("%-52s %8.0f ms  %s %s\n", search, time, found.substr(0, matches).c_str(),
                    end == std::string::npos ? "" : found.substr(end + 2).c_str());
    }
    for (int i = 0; i < 2; ++i) {
        std::string found;
        const double time = millisecondsOf([&]() { found = text(client.call("workspace_symbols", R"({"query":"get","maxResults":1})")); });
        std::printf("workspace_symbols %.0f ms %s\n", time, found.c_str());
    }
}

TEST(FindInFilesGui, DISABLED_TimesTypingWhileABigFolderIsSearched) {
    if (bigFolder().empty()) {
        GTEST_SKIP() << "CODETOOLS_SEARCH_FOLDER isn't set";
    }
    Folder folder;
    folder.settings("standard");
    const fs::path typedIn = fs::path(bigFolder()) / "aaa_typed.cpp";
    std::ofstream(typedIn, std::ios::binary) << "// here:\nint main() { return 0; }\n";
    std::vector<std::string> arguments = folder.arguments();
    arguments[0] = bigFolder();
    guitest::App app(CODETOOLS_EXE, arguments);
    open(app, "aaa_typed.cpp", "int main");
    ::Sleep(5000);
    const auto letters = [&](const std::function<bool()>& going) {
        std::vector<double> times;
        caretAt(app, "\n", 0);
        while (times.size() < 60 && going()) {
            times.push_back(millisecondsOf([&]() { app.key('E'); }));
        }
        return times;
    };
    std::printf("no search:                %s\n", spread(letters([]() { return true; })).c_str());
    // The first finds nothing and reads every file; the second fills the list with 10,000 rows.
    for (const wchar_t* what : { L"(a|b|c)+qqnowhere", L"return" }) {
        app.key('F', true, true);
        if ((what[0] == L'(') != has(app.property("findInFilesRegex", "checked"), "true")) {
            app.click("findInFilesRegex");
            app.key('F', true, true);
        }
        app.key('A', true);
        app.type(what);
        app.key(VK_RETURN);
        const std::vector<double> during = letters([&]() { return has(app.property("findInFilesFind", "text"), "Stop"); });
        std::printf("while searching (%zu keys): %s   %s\n", during.size(), during.empty() ? "it was over first" : spread(during).c_str(),
                    app.property("referencesSummary", "text").c_str());
    }
    std::printf("after, with the list full: %s\n", spread(letters([]() { return true; })).c_str());
}
