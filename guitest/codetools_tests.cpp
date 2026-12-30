// GUI tests of the codetools IDE (ide/): the real codetools.exe driven with SendInput and read over its automation pipe.
// Each test gets its own session file (--session) and no MCP server (--no-mcp), so a codetools the user has open is
// left alone. Run directly:  <build>\guitest\Debug\codetools_guitests.exe

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

// A temp folder, removed again (with the session file kept inside it).
class TempFolder {
public:
    explicit TempFolder(const std::string& prefix) {
        path_ = fs::temp_directory_path() / (prefix + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~TempFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    fs::path project() const { return path_ / "project"; }
    fs::path session() const { return path_ / "session.json5"; }
    void write(const std::string& name, const std::string& text) const {
        std::ofstream(project() / name, std::ios::binary) << text;
    }

private:
    fs::path path_;
};

guitest::App launchCodetools(const TempFolder& folder) {
    return guitest::App(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp" });
}

// Polls `done` every 100 ms until it holds or `timeout` passes; reading errors count as "not yet".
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

// A reflected string property's value without its quotes.
std::string stringProperty(guitest::App& app, const std::string& view, const std::string& property) {
    std::string value = app.property(view, property);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

// One Ninja preset, one executable.
void writeTinyProject(const TempFolder& folder, const std::string& mainCpp) {
    folder.write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "displayName": "Ninja Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
   "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    folder.write("main.cpp", mainCpp);
}

std::string buildStatus(guitest::App& app) {
    return stringProperty(app, "buildStatus", "text");
}

} // namespace

TEST(CodetoolsGui, TheBuildMenuListsTheBuildCommands) {
    TempFolder folder("codetools_gui_menu_");
    guitest::App app = launchCodetools(folder);
    std::vector<std::string> texts;
    for (const guitest::MenuEntry& item : app.openMenu("menuBar", "Build")) {
        if (!item.separator) {
            texts.push_back(item.text);
        }
    }
    app.closeMenu();
    EXPECT_EQ(texts, (std::vector<std::string>{ "Configure", "Build", "Rebuild", "Clean", "Build Installer", "Installer Settings...",
                                               "Show Installer in Explorer", "Cancel Build" }));
    EXPECT_NO_THROW(app.find("buildPreset"));
    EXPECT_NO_THROW(app.find("problemsTable"));
}

TEST(CodetoolsGui, ABuildErrorIsAProblemThatOpensItsLineAndAFixedBuildClearsIt) {
    TempFolder folder("codetools_gui_build_");
    writeTinyProject(folder, "int main()\n{\n    return missing;\n}\n");
    guitest::App app = launchCodetools(folder);
    // The folder's presets are read once the explorer has opened it.
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !stringProperty(app, "statusFolder", "text").empty(); }));

    app.chooseMenuItem("menuBar", "Build", "Build");
    // Configure + build of one file; the first run also captures the VS environment.
    ASSERT_TRUE(waitFor(std::chrono::minutes(3), [&]() { return buildStatus(app).find("failed") != std::string::npos; }))
        << "build status: " << buildStatus(app);
    guitest::Reply problems = app.table("problemsTable");
    ASSERT_EQ(1, static_cast<int>(problems.number("rowCount"))) << problems.raw();
    const std::string row = problems.objects("rows").front().text("text");
    EXPECT_NE(row.find("C2065"), std::string::npos) << row;
    EXPECT_NE(row.find("main.cpp"), std::string::npos) << row;

    // Clicking the problem opens main.cpp with the caret on the error's line.
    app.clickTableRow("problemsTable", "C2065");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("missing") != std::string::npos; }));
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 3; }))
        << "caret line " << app.caret("cppEditorText").number("line");

    // Fixed on disk (the open tab reloads), then Ctrl+Shift+B builds again.
    folder.write("main.cpp", "int main()\n{\n    return 0;\n}\n");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("return 0;") != std::string::npos; }));
    app.key('B', true, true);
    ASSERT_TRUE(waitFor(std::chrono::minutes(3), [&]() { return buildStatus(app).find("succeeded") != std::string::npos; }))
        << "build status: " << buildStatus(app);
    EXPECT_EQ(0, static_cast<int>(app.table("problemsTable").number("rowCount")));
    EXPECT_TRUE(fs::exists(folder.project() / "out" / "ninja-debug" / "tiny.exe"));

    // The explorer, open since before the first configure, has read the preset's build folder.
    app.clickSegment("explorerModes", 2);   // Products
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() {
        app.findRow("explorerTree", "Applications");
        return true;
    })) << "Products never showed the build";
}

TEST(CodetoolsGui, AFolderWithoutPresetsBuildsWithTheBuiltInDefault) {
    TempFolder folder("codetools_gui_nopresets_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    folder.write("main.cpp", "int main() { return 0; }\n");
    guitest::App app = launchCodetools(folder);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return !stringProperty(app, "statusFolder", "text").empty(); }));

    app.chooseMenuItem("menuBar", "Build", "Build");
    ASSERT_TRUE(waitFor(std::chrono::minutes(3), [&]() { return buildStatus(app).find("succeeded") != std::string::npos; }))
        << "build status: " << buildStatus(app);
    EXPECT_TRUE(fs::exists(folder.project() / "out" / "build" / "default-debug" / "tiny.exe"));
}

// Hover and Go to Definition in a C++ file come from the editor's own libclang parse: resting the pointer on a name
// shows what it is, F12 on a call opens the header with the definition.
TEST(CodetoolsGui, HoverSaysWhatACppNameIsAndF12OpensItsDefinition) {
    TempFolder folder("codetools_gui_cpp_hover_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(shop CXX)\nadd_executable(shop main.cpp)\n");
    folder.write("item.h", "#pragma once\n"
                           "/// One thing for sale.\n"
                           "struct Item\n"
                           "{\n"
                           "    int price = 0;\n"
                           "    int cost() const { return price * 2; }\n"
                           "};\n");
    folder.write("main.cpp", "#include \"item.h\"\n"
                             "int main()\n"
                             "{\n"
                             "    Item item;\n"
                             "    int total = item.cost();\n"
                             "    return total;\n"
                             "}\n");
    guitest::App app = launchCodetools(folder);
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("item.cost") != std::string::npos; }));
    const std::string text = app.textOf("cppEditorText");

    // The parse may still be running: rest again (off the name, then on it) until the tooltip says it.
    const auto hoverSays = [&](std::size_t at, const std::string& expected) {
        return waitFor(std::chrono::seconds(30), [&]() {
            app.hoverText("cppEditorText", text.find("int main"));
            ::Sleep(100);
            app.hoverText("cppEditorText", at);
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            while (std::chrono::steady_clock::now() < end) {
                if (app.tooltipText() == expected) {
                    return true;
                }
                ::Sleep(100);
            }
            return false;
        });
    };
    EXPECT_TRUE(hoverSays(text.find("total;") + 1, "local int total")) << "tooltip: '" << app.tooltipText() << "'";
    EXPECT_TRUE(hoverSays(text.find("Item item") + 1, "struct Item\nsize 4 bytes, alignment 4\nOne thing for sale.")) << "tooltip: '" << app.tooltipText() << "'";
    EXPECT_TRUE(hoverSays(text.find("cost") + 1, "method int Item::cost() const")) << "tooltip: '" << app.tooltipText() << "'";

    app.clickAt(app.textPoint("cppEditorText", text.find("cost") + 1));
    app.key(VK_F12);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("struct Item") != std::string::npos; }))
        << "item.h didn't open";
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 6; }))
        << "caret line " << app.caret("cppEditorText").number("line");
}

// Typing a plain word opens the list too: "it" lists the local `item`; typed out in full, Enter is a new line, not a
// choice; a word in a comment opens nothing.
// An unfinished line isn't marked while it is being typed: only once typing pauses for long (the squiggle alone), and with its
// message when the caret leaves it.
TEST(CodetoolsGui, AnUnfinishedLineIsNotMarkedWhileItIsTyped) {
    TempFolder folder("codetools_gui_unfinished_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(shop CXX)\nadd_executable(shop main.cpp)\n");
    folder.write("main.cpp", "int main()\n{\n    int total = 0;\n    \n    return total;\n}\n");
    guitest::App app = launchCodetools(folder);
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }))
        << app.segment("explorerModes", 0).raw() << "\n" << app.tree("explorerTree", 20).raw();
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("int total") != std::string::npos; }));
    const auto marks = [&]() {
        std::string out;
        for (const guitest::Reply& range : app.textStyles("cppEditorText").objects("ranges")) {
            const std::string style = range.text("style");
            if (style.rfind("problem", 0) == 0) {
                out += (out.empty() ? "" : " ") + style;
            }
        }
        return out;
    };
    std::this_thread::sleep_for(std::chrono::seconds(2));   // the first parse
    ASSERT_EQ(marks(), "");

    app.clickAt(app.textPoint("cppEditorText", app.textOf("cppEditorText").find("    \n    return") + 4));
    app.type(L"total");
    const auto typed = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - typed < std::chrono::milliseconds(1300)) {   // past the diagnostics delay
        ASSERT_EQ(marks(), "") << "still on the line";
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT_TRUE(waitFor(std::chrono::seconds(4), [&]() { return marks() == "problemQuiet"; })) << marks();
    app.key(VK_ESCAPE);   // a completion list still open
    app.key(VK_UP);
    EXPECT_TRUE(waitFor(std::chrono::seconds(2), [&]() { return marks() == "problem"; })) << marks();
}

TEST(CodetoolsGui, CompletionOpensWhileTypingAPlainWord) {
    TempFolder folder("codetools_gui_cpp_word_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(shop CXX)\nadd_executable(shop main.cpp)\n");
    folder.write("main.cpp", "struct Item\n"
                             "{\n"
                             "    int price = 0;\n"
                             "};\n"
                             "int main()\n"
                             "{\n"
                             "    Item item;\n"
                             "    return 0;\n"
                             "}\n");
    guitest::App app = launchCodetools(folder);
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("Item item;") != std::string::npos; }));
    const auto listed = [&]() {
        std::vector<std::string> names;
        try {
            for (const guitest::DrawnItem& item : app.items("completionList")) {
                names.push_back(item.text);
            }
        }
        catch (const std::exception&) {
            // closed
        }
        return names;
    };

    const std::string text = app.textOf("cppEditorText");
    app.clickAt(app.textPoint("cppEditorText", text.find("return 0")));
    app.type(L"it");
    const auto selected = [&]() {
        try {
            for (const guitest::DrawnItem& item : app.items("completionList")) {
                if (item.selected) {
                    return item.text;
                }
            }
        }
        catch (const std::exception&) {
        }
        return std::string();
    };
    // Best fit first: the local, then the class in another case (its constructors merged into its row); worse fits
    // (`int`: the letters in order) after them. The best is selected.
    const auto firstTwo = [&]() {
        const std::vector<std::string> names = listed();
        return names.size() >= 2 ? std::vector<std::string>{ names[0], names[1] } : names;
    };
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return firstTwo() == std::vector<std::string>{ "item", "Item" }; }))
        << [&]() { std::string all; for (const std::string& name : listed()) { all += name + ","; } return all; }();
    EXPECT_EQ(selected(), "item");
    app.type(L"em");
    EXPECT_EQ(selected(), "item");
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("    item\n    return 0;") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_TRUE(listed().empty());

    // In a comment, typed at once (before the editor colors it): nothing opens.
    app.type(L"// it is");
    ::Sleep(1500);
    EXPECT_TRUE(listed().empty()) << listed().size();
    EXPECT_NE(app.textOf("cppEditorText").find("// it is"), std::string::npos);
}

// Completion in C++ (libclang, through the same list as bob): typing "item." lists Item's members; typing narrows them;
// Enter inserts the selected one (one undo step); Ctrl+Space asks at a word.
TEST(CodetoolsGui, CompletionListsACppObjectsMembersAfterADot) {
    TempFolder folder("codetools_gui_cpp_complete_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(shop CXX)\nadd_executable(shop main.cpp)\n");
    folder.write("main.cpp", "struct Item\n"
                             "{\n"
                             "    int price = 0;\n"
                             "    int cost() const { return price * 2; }\n"
                             "};\n"
                             "int main()\n"
                             "{\n"
                             "    Item item;\n"
                             "    return 0;\n"
                             "}\n");
    guitest::App app = launchCodetools(folder);
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("Item item;") != std::string::npos; }));
    const auto listed = [&]() {
        std::vector<std::string> names;
        try {
            for (const guitest::DrawnItem& item : app.items("completionList")) {
                names.push_back(item.text);
            }
        }
        catch (const std::exception&) {
            // closed
        }
        return names;
    };
    const auto has = [](const std::vector<std::string>& names, const char* name) {
        return std::find(names.begin(), names.end(), name) != names.end();
    };

    // At the start of "return 0;": type "item." there.
    const std::string text = app.textOf("cppEditorText");
    app.clickAt(app.textPoint("cppEditorText", text.find("return 0")));
    app.type(L"item.");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { const auto names = listed(); return has(names, "price") && has(names, "cost"); }))
        << "listed " << listed().size();
    app.type(L"pr");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !listed().empty() && listed().front() == "price"; })) << listed().size();
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("item.pricereturn 0;") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_TRUE(listed().empty());
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("item.prreturn 0;") != std::string::npos; }))
        << "one undo step: " << app.textOf("cppEditorText");

    // Ctrl+Space after "item.pr" asks again; clicking the row inserts it, and the keys still go to the text.
    app.key(VK_SPACE, true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return !listed().empty() && listed().front() == "price"; })) << listed().size();
    app.clickAt(app.items("completionList").front().center(), false);   // not to the front: the popup never activates
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("item.pricereturn 0;") != std::string::npos; }))
        << app.textOf("cppEditorText");
    EXPECT_TRUE(listed().empty());
    app.type(L";");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textOf("cppEditorText").find("item.price;return 0;") != std::string::npos; }))
        << app.textOf("cppEditorText");
}

// Completion and signature help come from the file's own completion parse: they show while the diagnostics parse is stuck
// (--test-hold-diagnostics: it waits for as long as the file exists).
TEST(CodetoolsGui, CompletionAndSignatureHelpDontWaitForTheDiagnostics) {
    TempFolder folder("codetools_gui_cpp_unit_");
    folder.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(shop CXX)\nadd_executable(shop main.cpp)\n");
    folder.write("main.cpp", "struct Item\n"
                             "{\n"
                             "    int price = 0;\n"
                             "};\n"
                             "int area(int width, int height);\n"
                             "double area(double radius);\n"
                             "int main()\n"
                             "{\n"
                             "    Item item;\n"
                             "    \n"
                             "    return 0;\n"
                             "}\n");
    const fs::path hold = folder.session().parent_path() / "hold";
    guitest::App app(CODETOOLS_EXE, { folder.project().string(), "--session", folder.session().string(), "--no-mcp",
                                      "--test-hold-diagnostics", hold.string() });
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", "main.cpp"); return true; }));
    app.doubleClickRow("explorerTree", "main.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.textOf("cppEditorText").find("Item item;") != std::string::npos; }));
    const auto drawn = [&](const char* view) {
        std::vector<guitest::DrawnItem> items;
        try {
            items = app.items(view);
        }
        catch (const std::exception&) {
            // closed
        }
        return items;
    };
    const auto listsPrice = [&]() {
        const std::vector<guitest::DrawnItem> items = drawn("completionList");
        return std::any_of(items.begin(), items.end(), [](const guitest::DrawnItem& item) { return item.text == "price"; });
    };
    // The bold parameter of the overload shown, "" when closed.
    const auto parameter = [&]() {
        const std::vector<guitest::DrawnItem> items = drawn("signatureTip");
        return items.empty() ? std::string() : items.front().detail;
    };

    // The first completion starts the unit; the list closes with Escape.
    app.clickAt(app.textPoint("cppEditorText", app.textOf("cppEditorText").find("\n    return 0")));
    app.type(L"item.");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), listsPrice));
    app.key(VK_ESCAPE);
    app.type(L"price;");
    app.key(VK_RETURN);
    ::Sleep(6000);   // parsed, and the parse after typing stops done

    std::ofstream(hold) << "held";
    app.type(L"item.");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), listsPrice)) << "waited for the diagnostics";
    app.key(VK_ESCAPE);
    app.type(L"price;");
    app.key(VK_RETURN);

    app.type(L"area(");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !parameter().empty(); })) << "no signature help";
    const std::string first = parameter();
    app.key(VK_DOWN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return !parameter().empty() && parameter() != first; })) << "the other overload";
    app.type(L"1,");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return parameter() == "int height"; })) << parameter();
    app.type(L" 2)");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return parameter().empty(); })) << "still open after )";
    app.type(L"; area(");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !parameter().empty(); }));
    app.key(VK_ESCAPE);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return parameter().empty(); })) << "still open after Escape";
    std::error_code ignored;
    fs::remove(hold, ignored);
}
