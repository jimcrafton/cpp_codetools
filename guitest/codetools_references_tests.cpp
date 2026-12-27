// Find All References (Shift+F12) and Rename (F2), for C++ and bob (docs/feature-roadmap.md rows 21 and 21b).
// ReferencesMcp needs no mouse or keyboard: find_references and rename_symbol over the IDE's MCP pipe.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=References*

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <chrono>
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
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_references_" + std::to_string(::GetTickCount64()));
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
    return "\\\\.\\pipe\\codetools-guitest-refs-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64());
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

// Shift+F12 until the index has every use.
bool finds(guitest::App& app, std::size_t count) {
    return waitFor(std::chrono::seconds(60), [&]() {
        app.key(VK_F12, false, true);
        return waitFor(std::chrono::seconds(3), [&]() { return uses(app).size() == count; });
    });
}

bool boxShown(guitest::App& app) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.find("renameBox").visible; });
}

}  // namespace

TEST(ReferencesMcp, FindsAndRenamesAMemberAcrossFiles) {
    Folder folder;
    folder.writeCpp();
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    const std::string header = json(folder.file("shape.h").string());
    std::string found;
    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() {
        found = text(client.call("find_references", R"({"path":)" + header + R"(,"name":"area"})"));
        return found.find("\"count\":4") != std::string::npos;
    })) << found;
    EXPECT_NE(found.find("\"kind\":\"declaration\""), std::string::npos) << found;
    EXPECT_NE(found.find("\"kind\":\"definition\""), std::string::npos) << found;
    EXPECT_NE(found.find("\"kind\":\"call\""), std::string::npos) << found;
    EXPECT_NE(found.find("use.cpp"), std::string::npos) << found;

    // By line and column, relative to the folder: the same symbol.
    found = text(client.call("find_references", R"({"path":"use.cpp","line":2,"column":38})"));
    EXPECT_NE(found.find("\"count\":4"), std::string::npos) << found;
    EXPECT_NE(text(client.call("find_references", R"({"path":"use.cpp","name":"nowhere"})")).find("\"ok\":false"), std::string::npos);
    EXPECT_NE(text(client.call("find_references", R"({"path":"use.cpp"})")).find("say which symbol"), std::string::npos);

    // Refused: nothing changes.
    const std::string refused = text(client.call("rename_symbol", R"({"path":"shape.h","name":"area","newName":"size_"})"));
    EXPECT_NE(refused.find("\"ok\":false"), std::string::npos) << refused;

    const std::string renamed = text(client.call("rename_symbol", R"({"path":"shape.h","name":"area","newName":"extent"})"));
    EXPECT_NE(renamed.find("\"ok\":true"), std::string::npos) << renamed;
    EXPECT_NE(renamed.find("\"undo\":\"Claude: "), std::string::npos) << renamed;
    EXPECT_NE(renamed.find("Renamed area to extent (4 places)"), std::string::npos) << renamed;
    EXPECT_NE((document(client, folder.file("use.cpp"))).find("s.extent() + s.extent()"), std::string::npos);
    EXPECT_NE((document(client, folder.file("shape.h"))).find("int extent() const;"), std::string::npos);
    EXPECT_EQ(readFile(folder.file("use.cpp")), kUse) << "never saved";
}

TEST(ReferencesMcp, FindsAndRenamesABobMessageAndSaysWhyNot) {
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
        found = text(client.call("find_references", R"({"path":"shapes.bob","name":"area"})"));
        return found.find("app.bob") != std::string::npos;
    })) << found;
    EXPECT_NE(found.find("\"kind\":\"send\""), std::string::npos) << found;

    const std::string refused = text(client.call("rename_symbol", R"({"path":"shapes.bob","name":"area","newName":"not a name"})"));
    EXPECT_NE(refused.find("\"ok\":false"), std::string::npos) << refused;

    const std::string renamed = text(client.call("rename_symbol", R"({"path":"shapes.bob","name":"area","newName":"extent"})"));
    EXPECT_NE(renamed.find("\"ok\":true"), std::string::npos) << renamed;
    EXPECT_NE((document(client, folder.file("app.bob"))).find("return s extent;"), std::string::npos);
    EXPECT_NE((document(client, folder.file("shapes.bob"))).find("msg extent -> int32"), std::string::npos);
    EXPECT_EQ(readFile(folder.file("app.bob")), kApp) << "never saved";
}

// Read-only finds and may not rename.
TEST(ReferencesMcp, TheReadOnlyPolicyFindsButDoesNotRename) {
    Folder folder;
    folder.writeCpp();
    folder.settings("read-only");
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
    guitest::McpClient client(pipe);
    const std::string tools = client.toolNames();
    EXPECT_NE(tools.find(",find_references,"), std::string::npos) << tools;
    EXPECT_EQ(tools.find(",rename_symbol,"), std::string::npos) << tools;
    EXPECT_NE(text(client.call("rename_symbol", R"({"path":"shape.h","name":"area","newName":"extent"})")).find("\"ok\":false"), std::string::npos);
}

// A path relative to the folder that leads out of it asks, as an absolute one does: for both tools.
TEST(ReferencesMcp, ARelativePathOutOfTheFolderAsksTheUser) {
    for (const char* tool : { "find_references", "rename_symbol" }) {
        Folder folder;
        folder.writeCpp();
        std::ofstream(folder.root() / "secret.h", std::ios::binary) << "int secret();\n";
        const std::string pipe = pipeName();
        guitest::App app(CODETOOLS_EXE, folder.arguments(pipe));
        guitest::McpClient client(pipe);
        auto answer = std::async(std::launch::async, [&]() {
            try {
                return text(client.call(tool, R"({"path":"../secret.h","name":"secret","newName":"known"})"));
            } catch (const std::exception&) {
                return std::string("closed");
            }
        });
        EXPECT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return app.property("mcpRequestBar", "visible") == "true"; })) << tool;
        app.requestClose();   // never answered
        const std::string got = answer.get();
        EXPECT_EQ(got.find("\"ok\":true"), std::string::npos) << tool << got;
    }
}

TEST(ReferencesGui, ShiftF12ListsTheUsesAndF8StepsThroughThem) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "use.cpp", "twice");
    caretAt(app, "s.area()", 4);
    ASSERT_TRUE(finds(app, 4)) << state(app);
    std::vector<std::string> files;
    for (const guitest::DrawnItem& row : app.items("referencesPanelView")) {
        if (row.kind == "file") {
            files.push_back(row.text.substr(0, row.text.find(' ')));
        }
    }
    EXPECT_EQ(files.size(), 3u) << state(app);

    // F8 goes round all four, through the three files, the row selected and the caret on its line.
    std::string tabs;
    for (std::size_t i = 0; i < 4; ++i) {
        app.key(VK_F8);
        ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
            return status(app).find(std::to_string(i + 1) + " of 4") != std::string::npos;
        })) << i << "\n" << state(app);
        tabs += shownTab(app) + ",";
        const std::vector<guitest::DrawnItem> rows = uses(app);
        ASSERT_EQ(rows.size(), 4u);
        EXPECT_TRUE(rows[i].selected) << i << "\n" << state(app);
    }
    for (const char* name : { "shape.h", "shape.cpp", "use.cpp" }) {
        EXPECT_NE(tabs.find(name), std::string::npos) << tabs;
    }
    app.key(VK_F8, false, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return status(app).find("3 of 4") != std::string::npos; })) << state(app);

    // A click goes there too.
    app.clickAt(uses(app)[0].center());
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return status(app).find("1 of 4") != std::string::npos; })) << state(app);
}

TEST(ReferencesGui, F2RenamesAcrossFilesInOneUndoStep) {
    Folder folder;
    folder.writeCpp();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "shape.cpp", "Shape::area");
    caretAt(app, "Shape::area", 9);
    ASSERT_TRUE(finds(app, 4)) << state(app);
    caretAt(app, "Shape::area", 9);

    // Escape leaves everything as it was.
    app.key(VK_F2);
    ASSERT_TRUE(boxShown(app)) << state(app);
    EXPECT_EQ(app.textOf("inlineEditText"), "area");
    app.key(VK_ESCAPE);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() {
        try {
            return !app.find("renameBox").visible;
        } catch (const std::exception&) {
            return true;   // freed
        }
    }));

    app.key(VK_F2);
    ASSERT_TRUE(boxShown(app)) << state(app);
    app.type(L"extent");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return app.textOf("cppEditorText") == replaced(kSource, "area", "extent"); }))
        << app.textOf("cppEditorText") << state(app);
    EXPECT_NE(status(app).find("4 places in 3 files"), std::string::npos) << status(app);
    EXPECT_EQ(readFile(folder.file("use.cpp")), kUse) << "never saved";
    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText") == kSource; })) << app.textOf("cppEditorText");
    open(app, "use.cpp", "twice");
    EXPECT_EQ(app.textOf("cppEditorText"), kUse);
}

TEST(ReferencesGui, ARefusedBobRenameShowsItsReasonAndAnotherNameWorks) {
    if (!haveBob()) {
        GTEST_SKIP() << "no bob under " << BOB_TEST_ROOT;
    }
    Folder folder;
    folder.writeBob();
    guitest::App app(CODETOOLS_EXE, folder.arguments());
    open(app, "app.bob", "s area");
    caretAt(app, "s area", 4);
    ASSERT_TRUE(finds(app, 2)) << state(app);
    caretAt(app, "s area", 4);
    app.key(VK_F2);
    ASSERT_TRUE(boxShown(app)) << state(app);
    app.type(L"not a name");
    app.key(VK_RETURN);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return status(app).find("Not renamed: ") != std::string::npos; })) << state(app);
    EXPECT_TRUE(app.find("renameBox").visible) << "the box stays for another try";
    EXPECT_EQ(app.textOf("cppEditorText"), kApp);

    app.key('A', true);
    app.type(L"extent");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText") == replaced(kApp, "s area", "s extent"); }))
        << app.textOf("cppEditorText") << state(app);
}
