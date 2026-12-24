// GUI tests of the Python Console panel (docs/feature-roadmap.md, feature 37, PY-0): the real interpreter, real keys.

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>

namespace {

namespace fs = std::filesystem;

bool waitFor(const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (done()) {
            return true;
        }
        ::Sleep(50);
    }
    return false;
}

class ScriptingGui : public testing::Test {
protected:
    ScriptingGui()
        : root_(fs::canonical(fs::temp_directory_path()) / ("codetools_gui_python_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(root_ / "folder");
        std::ofstream(root_ / "folder" / "tool.py") << "def run():\n    return 42  # note\n";
    }
    ~ScriptingGui() override {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    std::vector<std::string> arguments() const {
        return {(root_ / "folder").string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp"};
    }
    static std::string transcript(guitest::App& app) { return app.textOf("pythonConsoleOutput"); }
    static bool shows(guitest::App& app, const std::string& text) {
        return waitFor([&]() { return transcript(app).find(text) != std::string::npos; });
    }
    static void open(guitest::App& app) {
        app.chooseMenuItem("menuBar", "View", "Python Console");
        ASSERT_TRUE(waitFor([&]() { return app.focusedName() == "pythonConsoleInput"; })) << app.focusedName();
    }
    static void run(guitest::App& app, const std::wstring& code) {
        app.type(code);
        app.key(VK_RETURN);
    }

    fs::path root_;
};

} // namespace

TEST_F(ScriptingGui, RunsALineAndRecallsIt) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    EXPECT_EQ(transcript(app), "") << "no interpreter before the first line";
    run(app, L"print(1+1)");
    ASSERT_TRUE(shows(app, ">>> print(1+1)\n2\n")) << transcript(app);
    EXPECT_EQ(transcript(app).rfind("Python 3.13.18\n", 0), 0u) << transcript(app);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "");
    EXPECT_FALSE(app.find("pythonConsoleCancel").enabled);

    run(app, L"1/0");
    EXPECT_TRUE(shows(app, "ZeroDivisionError")) << transcript(app);
    app.key(VK_UP);
    app.key(VK_UP);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "print(1+1)");
    app.key(VK_DOWN);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "1/0");
    app.key(VK_DOWN);
    EXPECT_EQ(app.textOf("pythonConsoleInput"), "");
}

TEST_F(ScriptingGui, EscapeAndCancelStopAScriptAndTheWindowStaysAlive) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"while True: pass");
    ASSERT_TRUE(shows(app, "running...")) << transcript(app);
    app.key(VK_ESCAPE);
    ASSERT_TRUE(shows(app, "Script cancelled")) << transcript(app);

    // One that prints as fast as it can: the window still answers.
    run(app, L"while True: print('flood')");
    ASSERT_TRUE(shows(app, "flood\n")) << transcript(app);
    const auto asked = std::chrono::steady_clock::now();
    ASSERT_TRUE(app.find("pythonConsoleCancel").enabled);
    app.click("pythonConsoleCancel");
    ASSERT_TRUE(waitFor([&]() { return !app.find("pythonConsoleCancel").enabled; }));
    const auto took = std::chrono::steady_clock::now() - asked;
    RecordProperty("floodCancelMs", static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
    EXPECT_LT(took, std::chrono::seconds(10));
}

TEST_F(ScriptingGui, TheWindowClosesWhileAScriptRuns) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"while True: pass");
    ASSERT_TRUE(shows(app, "running...")) << transcript(app);
    EXPECT_TRUE(app.closeWindow());
}

TEST_F(ScriptingGui, APythonFileIsColored) {
    guitest::App app(CODETOOLS_EXE, arguments());
    app.clickSegment("explorerModes", 0);   // Files
    ASSERT_TRUE(waitFor([&]() {
        try {
            app.doubleClickRow("explorerTree", "tool.py");
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }));
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("def run") != std::string::npos; }));
    ASSERT_TRUE(waitFor([&]() { return !app.textStyles("cppEditorText").objects("ranges").empty(); }));
    bool keyword = false;
    for (const guitest::Reply& range : app.textStyles("cppEditorText").objects("ranges")) {
        keyword = keyword || (range.number("start") == 0 && range.number("length") == 3 && range.text("style").find("keyword") != std::string::npos);
    }
    EXPECT_TRUE(keyword) << app.textStyles("cppEditorText").raw();
}

// The module against the real editor: opened, edited (one undo step), saved, and what goes wrong is a Python error.
TEST_F(ScriptingGui, AScriptEditsAndSavesADocument) {
    const fs::path file = root_ / "folder" / "tool.py";
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"import codetools");
    run(app, L"d = codetools.open(r'" + file.wstring() + L"', line=2)");
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("return 42") != std::string::npos; })) << transcript(app);
    app.click("pythonConsoleInput");
    run(app, L"print(d.replace('42', '43'), d.dirty, d.lines(2, 2).strip())");
    ASSERT_TRUE(shows(app, "1 True return 43  # note\n")) << transcript(app);
    EXPECT_NE(app.textOf("cppEditorText").find("return 43"), std::string::npos);
    app.click("pythonConsoleInput");
    run(app, L"d.replace('nowhere', '')");
    EXPECT_TRUE(shows(app, "the text to replace was not found: \"nowhere\"")) << transcript(app);
    run(app, L"codetools.open(r'" + (root_ / "missing.py").wstring() + L"')");
    EXPECT_TRUE(shows(app, "no such file: " + (root_ / "missing.py").string())) << transcript(app);
    run(app, L"d.close()");
    EXPECT_TRUE(shows(app, "has unsaved edits")) << transcript(app);
    run(app, L"d.save(); print('saved', d.dirty, codetools.active_document().path == d.path)");
    ASSERT_TRUE(shows(app, "saved False True\n")) << transcript(app);
    std::ifstream in(file);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("return 43"), std::string::npos) << text;
    run(app, L"codetools.run_command('view.output'); print(len(codetools.commands()) > 20, len(codetools.output()) > 0)");
    EXPECT_TRUE(shows(app, "True True\n")) << transcript(app);
}

// A script may close the window it runs in: file.exit only asks for it, so the call returns first.
TEST_F(ScriptingGui, AScriptMayExitTheIde) {
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    app.type(L"import codetools; codetools.run_command('file.exit')");
    app.pressKey(VK_RETURN);   // not key(): it would wait for an answer from a window that is going
    EXPECT_TRUE(waitFor([&]() { return !app.running(); }, std::chrono::seconds(10)));
}

// PY-2 on a real CMake project: configure, edit the code, the CMake file and a class, build; then one undo for all of it.
TEST_F(ScriptingGui, AScriptEditsAndBuildsAProjectAndOneUndoTakesItBack) {
    const fs::path folder = root_ / "folder";
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    const std::string cmake = "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n";
    const std::string mainText = "#include \"shape.h\"\nint main() { return Shape().sides(); }\n";
    write(folder / "CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write(folder / "CMakeLists.txt", cmake);
    write(folder / "main.cpp", mainText);
    write(folder / "shape.h", "#pragma once\nclass Shape {\npublic:\n    int sides() const { return 0; }\n};\n");
    write(folder / "extra.cpp", "int extra() { return 0; }\n");
    write(root_ / "script.py", R"PY(
import codetools, os, time
folder = os.environ_folder
def at(name): return os.path.join(folder, name)
print('configured', codetools.configure().succeeded)
end = time.monotonic() + 60
while time.monotonic() < end:
    try:
        if codetools.find_classes('Shape')['classes'] and codetools.targets(): break
    except codetools.Error: pass
    time.sleep(0.2)
print('targets', [t.name for t in codetools.targets()])
main = codetools.open(at('main.cpp'))
main.replace('int main()', 'int extra();\nint main()')
main.replace('return Shape().sides();', 'return Shape().sides() + extra();')
print('added', codetools.add_source('tiny', at('extra.cpp')).applied)
done = codetools.edit_classes([{'op': 'add_field', 'class': 'Shape', 'declaration': 'int count_ = 0'}])
print('class', len(done['operations']), done['checks_running'], done['problems'])
state = codetools.build()
print('built', state.succeeded, state.errors)
if not state.succeeded: print(codetools.build_output())
print('listed', any(s['path'].endswith('extra.cpp') for s in codetools.cmake_target('tiny')['sources']))
print('finished')
)PY");
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"import os; os.environ_folder = r'" + folder.wstring() + L"'");
    run(app, L"exec(open(r'" + (root_ / "script.py").wstring() + L"').read())");
    ASSERT_TRUE(waitFor([&]() {
        const std::string text = transcript(app);
        return text.find("\nfinished\n") != std::string::npos || text.find("Error") != std::string::npos;
    }, std::chrono::minutes(3))) << transcript(app);
    const std::string text = transcript(app);
    for (const char* line : {"configured True", "targets ['tiny']", "added True", "class 1 False []", "built True 0", "listed True", "finished"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << "\n" << text;
    }

    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    open(app);   // the build brought its own panel up
    run(app, L"print([codetools.open(os.path.join(os.environ_folder, n)).text for n in ('main.cpp', 'CMakeLists.txt', 'shape.h')])");
    ASSERT_TRUE(shows(app, "return Shape().sides(); }\\n'")) << transcript(app);
    const std::string after = transcript(app).substr(text.size());
    EXPECT_EQ(after.find("extra"), std::string::npos) << after;
    EXPECT_EQ(after.find("count_"), std::string::npos) << after;
}

// PY-3: the folder's scripts in Tools > Scripts, and their handlers called for what really happens in the IDE.
TEST_F(ScriptingGui, AProjectScriptRunsFromTheMenuAndHearsWhatHappens) {
    const fs::path folder = root_ / "folder";
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    write(folder / "CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write(folder / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write(folder / "main.cpp", "int main()\n{\n    int seven = 7;\n    return seven - 7;\n}\n");
    const fs::path scripts = folder / ".codetools" / "scripts";
    fs::create_directories(scripts);
    write(scripts / "_shared.py", "def say(*what): print('heard', *what)\n");
    write(scripts / "watch.py", R"PY(import codetools, os
from _shared import say

@codetools.on("file_saved")
def saved(path):
    say("saved", os.path.basename(path))
    if path.endswith("main.cpp"):
        doc = codetools.open(path)
        doc.replace("int seven = 7;", "int seven = 7;  // tidy")
        doc.save()      # its own save does not call it again

@codetools.on("build_finished")
def built(state):
    say("built", state.action, state.succeeded)

@codetools.on("debugger_stopped")
def stopped(stop):
    say("stopped", os.path.basename(stop.file), stop.line, stop.function)

print("watching", __name__)
)PY");
    guitest::App app(CODETOOLS_EXE, arguments());
    ASSERT_TRUE(waitFor([&]() {
        try {
            app.clickSegment("explorerModes", 0);
            app.doubleClickRow("explorerTree", "main.cpp");
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }));
    std::vector<std::string> items;
    for (const guitest::MenuEntry& entry : app.openSubmenu("menuBar", "Tools", "Scripts")) {
        if (!entry.separator) {
            items.push_back(entry.text + (entry.enabled ? "" : " (disabled)"));
        }
    }
    app.closeMenu(2);
    EXPECT_EQ(items, (std::vector<std::string>{"Run Active File (disabled)", "watch"})) << "main.cpp is the active file; _shared is for import";

    app.chooseSubmenuItem("menuBar", "Tools", "Scripts", "watch");
    ASSERT_TRUE(shows(app, "watching __main__\n")) << transcript(app);
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.key('S', true);
    ASSERT_TRUE(shows(app, "on file_saved\nheard saved main.cpp\n")) << transcript(app);
    ASSERT_TRUE(waitFor([&]() {
        std::ifstream in(folder / "main.cpp", std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()).find("// tidy") != std::string::npos;
    }));

    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.key(VK_DOWN);
    app.key(VK_DOWN);
    app.key(VK_DOWN);
    app.key(VK_F9);
    app.key(VK_F5);
    ASSERT_TRUE(waitFor([&]() { return transcript(app).find("heard stopped main.cpp 4 main\n") != std::string::npos; }, std::chrono::minutes(3)))
        << transcript(app) << app.textOf("debugStatus");
    const std::string text = transcript(app);
    EXPECT_NE(text.find("heard built build True\n"), std::string::npos) << text;
    std::size_t saves = 0;
    for (std::size_t at = text.find("heard saved main.cpp"); at != std::string::npos; at = text.find("heard saved main.cpp", at + 1)) {
        ++saves;
    }
    EXPECT_EQ(saves, 1u) << text;
    app.key(VK_F5, false, true);

    // The active file, with edits: saved, then run.
    write(folder / "tool.py", "print('tool ran', typed)\n");
    app.clickSegment("explorerModes", 0);
    app.doubleClickRow("explorerTree", "tool.py");
    ASSERT_TRUE(waitFor([&]() { return app.textOf("cppEditorText").find("tool ran") != std::string::npos; }));
    app.click("cppEditorText");
    app.key(VK_HOME, true);
    app.type(L"typed = 7;");
    app.chooseSubmenuItem("menuBar", "Tools", "Scripts", "Run Active File");
    ASSERT_TRUE(shows(app, "tool ran 7\n")) << transcript(app);
}
