// bob in the class view (docs/class-view-plan.md section 7, CL-6 exit test): a bob folder's classes in Symbols and a
// diagram, `array of:` shown as Many, and an access drag that writes bob code. BobClassesMcp needs no mouse or keyboard:
// the same model and edits over the IDE's MCP pipe.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=BobClasses*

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
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* kShapes =
    "module shapes, 1.0.0\n"
    "{\n"
    "    interface {\n"
    "        class Shape {\n"
    "            public {\n"
    "                size: int32 := 1;\n"
    "            }\n"
    "            private {\n"
    "                @[weak] parent: Shape?;\n"
    "            }\n"
    "            msg area -> int32 { return size * size; }\n"
    "        }\n"
    "    }\n"
    "}\n";
const char* kApp =
    "program app, 1.0.0\n"
    "import shapes, 1.0;\n"
    "{\n"
    "    class Canvas {\n"
    "        public {\n"
    "            items: array of: Shape;\n"
    "        }\n"
    "        msg total -> int32 { s: Shape; return s area; }\n"
    "    }\n"
    "    msg main: (args: array) -> int32 { return 0; }\n"
    "}\n";

class BobFolder {
public:
    BobFolder() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_bobclasses_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write(project() / "shapes.bob", kShapes);
        write(project() / "app.bob", kApp);
        write(root_ / "settings.json5", "{ mcp: { policy: \"full\" }, bob: { root: \"" + fs::path(BOB_TEST_ROOT).generic_string() + "\" } }");
    }
    ~BobFolder() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "project"; }
    fs::path root() const { return root_; }

private:
    static void write(const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; }
    fs::path root_;
};

bool haveBobc() {
    return fs::exists(fs::path(BOB_TEST_ROOT) / "out" / "build" / "x64-release" / "bin" / "bobc.exe") ||
           fs::exists(fs::path(BOB_TEST_ROOT) / "out" / "build" / "x64-debug" / "bin" / "bobc.exe");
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

const char* kTree = "explorerTree";
const char* kCanvas = "diagramCanvas";

guitest::TreeRowInfo rowWith(guitest::App& app, const std::string& text) {
    for (const guitest::TreeRowInfo& row : app.tree(kTree, 400).rows()) {
        if (row.text.find(text) != std::string::npos) {
            return row;
        }
    }
    return guitest::TreeRowInfo();
}

guitest::DrawnItem itemWith(guitest::App& app, const std::string& kind, const std::string& text) {
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        if (item.kind == kind && item.text == text) {
            return item;
        }
    }
    return guitest::DrawnItem();
}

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

std::string describe(guitest::App& app) {
    std::string out = app.property("statusMessage", "text") + "\n";
    for (const guitest::DrawnItem& item : app.items(kCanvas)) {
        out += "  " + item.kind + ": " + item.text + (item.detail.empty() ? "" : " [" + item.detail + "]") + "\n";
    }
    return out;
}

}  // namespace

TEST(BobClassesMcp, ClassesRelationsAndAnAccessEdit) {
    if (!haveBobc()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    BobFolder folder;
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-bob-" + std::to_string(::GetCurrentProcessId());
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", (folder.root() / "session.json5").string(), "--settings",
                                      (folder.root() / "settings.json5").string(), "--mcp-pipe", pipe });
    guitest::McpClient client(pipe);
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };
    const auto has = [&text](const mcp::JsonReply& reply, const std::string& part) {
        EXPECT_NE(text(reply).find(part), std::string::npos) << part << "\n" << text(reply);
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() {
        return text(client.call("class_info", R"({"class":"Canvas"})")).find("shapes.Shape") != std::string::npos ||
               text(client.call("class_relations", R"({"class":"Canvas"})")).find("shapes.Shape") != std::string::npos;
    })) << text(client.call("class_find", "{}"));
    mcp::JsonReply relations = client.call("class_relations", R"({"class":"Canvas"})");
    has(relations, "\"many\"");
    has(relations, "\"owns\"");
    has(client.call("class_info", R"({"class":"Shape"})"), "\"language\":\"bob\"");
    EXPECT_FALSE(rowWith(app, "app").text.empty()) << "the module's row in Symbols";

    // area private: Canvas, in the other file, can't send it any more, and bobc says so.
    mcp::JsonReply edited = client.call("class_edit", R"({"operations":[{"op":"set_access","class":"Shape","member":"area","access":"private"}]})");
    EXPECT_TRUE(edited["ok"].get_bool(false)) << text(edited);
    has(edited, "app.bob");
    std::string path;
    for (char c : (folder.project() / "shapes.bob").string()) {
        path += c == '\\' ? "\\\\" : std::string(1, c);
    }
    const mcp::JsonReply now = client.call("read_document", "{\"path\":\"" + path + "\"}");
    has(now, "parent: Shape?;\\n                msg area -> int32 { return size * size; }\\n            }");
    EXPECT_EQ(readFile(folder.project() / "shapes.bob"), kShapes) << "never saved";
    has(client.call("class_info", R"({"class":"Shape"})"), "\"access\":\"private\"");
    // A message renamed: its sends in the other file too.
    has(client.call("class_edit", R"({"operations":[{"op":"set_access","class":"Shape","member":"area","access":"public"}]})"), "\"ok\":true");
    edited = client.call("class_edit", R"({"operations":[{"op":"rename","class":"Shape","member":"area","name":"extent"}]})");
    EXPECT_TRUE(edited["ok"].get_bool(false)) << text(edited);
    std::string appPath = path;
    appPath.replace(appPath.rfind("shapes.bob"), 10, "app.bob");
    has(client.call("read_document", "{\"path\":\"" + appPath + "\"}"), "return s extent;");
    has(client.call("class_info", R"({"class":"Shape"})"), "extent");
}

TEST(BobClassesGui, SymbolsADiagramAndAnAccessDrag) {
    if (!haveBobc()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    BobFolder folder;
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", (folder.root() / "session.json5").string(), "--settings",
                                      (folder.root() / "settings.json5").string(), "--no-mcp" });
    app.clickSegment("explorerModes", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !rowWith(app, "namespace app").text.empty(); })) << app.tree(kTree, 40).raw();
    app.toggleRow(kTree, "namespace app");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !rowWith(app, "class Canvas").text.empty(); })) << app.tree(kTree, 40).raw();
    const guitest::TreeRowInfo row = rowWith(app, "class Canvas");
    app.chooseContextMenuItem(POINT{ static_cast<LONG>(row.x + row.w / 3), static_cast<LONG>(row.y + row.h / 2) }, "Show in New Diagram");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !itemWith(app, "row", "area").kind.empty(); })) << describe(app);
    const guitest::DrawnItem edge = itemWith(app, "edge", "app.Canvas -> shapes.Shape");
    EXPECT_NE(edge.detail.find("owns *"), std::string::npos) << describe(app);
    EXPECT_NE(edge.detail.find("items"), std::string::npos) << describe(app);

    // Shape's private band is folded (the diagram was made for Canvas): its count says what is in it.
    const auto privateCount = [&app]() {
        const std::string detail = itemWith(app, "band", "private").detail;
        return detail.empty() ? 0 : std::stoi(detail);
    };
    ASSERT_EQ(privateCount(), 1) << describe(app);
    app.drag(itemWith(app, "row", "area").center(), itemWith(app, "band", "private").center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return privateCount() == 2; })) << describe(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.table("problemsTable").raw().find("app.bob") != std::string::npos; }))
        << app.table("problemsTable").raw() << describe(app);
    const auto showTab = [&app](const std::string& name) {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.text.rfind(name, 0) == 0) {
                app.clickAt(tab.center());
                return true;
            }
        }
        return false;
    };
    ASSERT_TRUE(showTab("shapes.bob"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        return app.textOf("cppEditorText").find("parent: Shape?;\n                msg area -> int32 { return size * size; }\n            }") != std::string::npos;
    })) << app.textOf("cppEditorText");

    // Ctrl+Z on the diagram: public again, and the error gone.
    ASSERT_TRUE(showTab("Canvas.ctd"));
    const guitest::ScreenRect canvas = app.find(kCanvas);
    app.clickAt(POINT{ static_cast<LONG>(canvas.x + canvas.w - 12), static_cast<LONG>(canvas.y + canvas.h - 12) });
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return privateCount() == 1 && bandOf(app, "area") == "public"; })) << describe(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.table("problemsTable").raw().find("app.bob") == std::string::npos; }))
        << app.table("problemsTable").raw();
    EXPECT_EQ(readFile(folder.project() / "shapes.bob"), kShapes) << "never saved";
}
