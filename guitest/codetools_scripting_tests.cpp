// GUI tests of the Python Console panel (docs/feature-roadmap.md, feature 37, PY-0): the real interpreter, real keys.

#include "McpTestClient.h"   // before windows.h and its min and max

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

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

// A label's or button's text (getText reads editors only): the property comes as JSON.
std::string shownText(guitest::App& app, const std::string& name) {
    const std::string json = app.property(name, "text");
    std::string text;
    for (std::size_t i = 1; i + 1 < json.size(); ++i) {
        i += json[i] == '\\' ? 1 : 0;
        text += json[i];
    }
    return text;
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
    run(app, L"import os; os.environ_folder = r'" + folder.wstring() + L"'; exec(open(r'" + (root_ / "script.py").wstring() + L"').read())");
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

// NP-4: a run that creates files and a target is one undo step, which deletes them again.
TEST_F(ScriptingGui, AScriptCreatesAFileAndATargetAndOneUndoTakesThemBack) {
    const fs::path folder = root_ / "folder";
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    write(folder / "CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write(folder / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write(folder / "main.cpp", "int main() { return 0; }\n");
    write(root_ / "script.py", R"PY(
import codetools, time
print('configured', codetools.configure().succeeded)
end = time.monotonic() + 60
while time.monotonic() < end and not codetools.targets(): time.sleep(0.2)
made = codetools.new_file('part.cpp', 'pair', add_to_target='auto')
print('file', made.applied, made.target, len(made.created), len(made.changed), made.configuring)
print('waited', codetools.wait_for_build().succeeded)
try: codetools.add_target('googletest', 'tiny_tests')
except codetools.Error as e: print('asks', 'GoogleTest' in str(e))
added = codetools.add_target('static', 'util', 'libs')
print('target', added.applied, added.target, added.configuring)
state = codetools.wait_for_build()
print('built', codetools.build().succeeded)
print('finished')
)PY");
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"exec(open(r'" + (root_ / "script.py").wstring() + L"').read())");
    ASSERT_TRUE(waitFor([&]() {
        const std::string text = transcript(app);
        return text.find("\nfinished\n") != std::string::npos || text.find("Error") != std::string::npos;
    }, std::chrono::minutes(3))) << transcript(app);
    const std::string text = transcript(app);
    for (const char* line : {"configured True", "file True tiny 2 1 True", "waited True", "asks True", "target True util True", "built True", "finished"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << "\n" << text;
    }
    EXPECT_TRUE(fs::exists(folder / "part.h") && fs::exists(folder / "part.cpp") && fs::exists(folder / "libs" / "util" / "CMakeLists.txt"));

    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    EXPECT_TRUE(waitFor([&]() { return !fs::exists(folder / "part.cpp") && !fs::exists(folder / "part.h") && !fs::exists(folder / "libs"); }, std::chrono::seconds(10)));
    open(app);
    run(app, L"print(codetools.open('" + (folder / "CMakeLists.txt").generic_wstring() + L"').text.count('util'), 'left')");
    ASSERT_TRUE(shows(app, "0 left")) << transcript(app);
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

// Who added which handler, Remove and Remove All, and which of them another folder takes away.
TEST_F(ScriptingGui, HandlersAreListedRemovedAndLeaveWithTheirFolder) {
    const fs::path scripts = root_ / "folder" / ".codetools" / "scripts";
    fs::create_directories(scripts);
    fs::create_directories(root_ / "other");
    const std::string adds = "import codetools\ndef saved(path): pass\ndef opened(path): print('heard', __file__)\n"
                             "codetools.on('file_saved', saved)\ncodetools.on('folder_opened', opened)\nprint('added')\n";
    std::ofstream(scripts / "watch.py", std::ios::binary) << adds;
    std::ofstream(scripts / "slow.py", std::ios::binary)
        << "import codetools, time\nprint('begun')\ntime.sleep(3)\ncodetools.on('folder_opened', print)\nprint('late', len(codetools.handlers()))\n";
    std::ofstream(root_ / "settings.json5", std::ios::binary) << "{ mcp: { policy: \"full\" } }";   // open_folder without a question
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-py-" + std::to_string(::GetTickCount64());
    std::vector<std::string> args = arguments();
    args.back() = "--mcp-pipe";
    args.push_back(pipe);
    guitest::App app(CODETOOLS_EXE, args);
    guitest::McpClient client(pipe);
    open(app);
    const auto button = [&]() { return shownText(app, "pythonConsoleHandlers"); };
    const auto becomes = [&](const std::string& text) { return waitFor([&]() { return button() == text; }); };
    // The button can count a handler just before the list has its row.
    const auto row = [&](int index) {
        const std::string name = "pythonHandler." + std::to_string(index);
        waitFor([&]() {
            try {
                shownText(app, name);
                return true;
            } catch (const std::exception&) {
                return false;
            }
        });
        return shownText(app, name);
    };
    EXPECT_EQ(button(), "Handlers");
    app.click("pythonConsoleHandlers");
    EXPECT_NE(shownText(app, "pythonHandlersTitle").find("No event handlers"), std::string::npos);

    run(app, L"codetools.on('file_saved', print); codetools.on('build_finished', len)");
    ASSERT_TRUE(becomes("Handlers (2)")) << transcript(app);
    EXPECT_EQ(row(0), "file_saved   print   console");
    app.click("pythonHandlerRemove.1");
    ASSERT_TRUE(becomes("Handlers (1)"));
    app.chooseSubmenuItem("menuBar", "Tools", "Scripts", "watch");
    ASSERT_TRUE(becomes("Handlers (3)")) << transcript(app);
    EXPECT_EQ(row(1), "file_saved   saved   " + (scripts / "watch.py").string());
    ASSERT_TRUE(waitFor([&]() { return app.find("pythonConsoleInput").enabled && !app.find("pythonConsoleCancel").enabled; }));
    app.click("pythonConsoleInput");
    run(app, L"exec(open(r'" + (scripts / "watch.py").wstring() + L"').read().replace('__file__', '\"console\"'))");
    ASSERT_TRUE(becomes("Handlers (5)")) << transcript(app);

    // Another folder: the project script's go, the console's stay (and only they hear of it).
    client.call("open_folder", "{\"path\":\"" + (root_ / "other").generic_string() + "\"}");
    ASSERT_TRUE(becomes("Handlers (3)")) << transcript(app);
    ASSERT_TRUE(shows(app, "heard console\n")) << transcript(app);
    EXPECT_EQ(transcript(app).find("heard " + scripts.string()), std::string::npos) << transcript(app);

    app.click("pythonHandlersRemoveAll");
    EXPECT_TRUE(becomes("Handlers"));

    // The folder closes while its script runs: what that adds afterwards goes too.
    client.call("open_folder", "{\"path\":\"" + (root_ / "folder").generic_string() + "\"}");
    app.chooseSubmenuItem("menuBar", "Tools", "Scripts", "slow");
    ASSERT_TRUE(shows(app, "begun\n")) << transcript(app);
    client.call("open_folder", "{\"path\":\"" + (root_ / "other").generic_string() + "\"}");
    ASSERT_TRUE(shows(app, "late 1\n")) << transcript(app);
    EXPECT_TRUE(waitFor([&]() { return !app.find("pythonConsoleCancel").enabled && button() == "Handlers"; })) << button();
}

// PY-4: a design built, given a controller and wired by a script; then one undo for all of it, the new header included.
TEST_F(ScriptingGui, AScriptDesignsAFormAndOneUndoTakesItBack) {
    const fs::path folder = root_ / "folder";
    const fs::path header = folder / "FormController.h";
    std::ofstream(folder / "form.newui", std::ios::binary)
        << "{\n  title: \"Form\",\n  rootView: { type: \"RootView\", childViews: [ { type: \"Label\", name: \"caption\", text: \"Hello\" } ] }\n}\n";
    std::ofstream(root_ / "script.py", std::ios::binary) << R"PY(
import codetools
codetools.open(form)
print('buttons', any('Button' in str(entry) for entry in codetools.designer_classes().values()))
print('added', codetools.designer_edit([{'op': 'add', 'class': 'Button', 'name': 'okButton', 'properties': {'text': 'Gr\u00fc\u00dfe \U0001f600'}}], 'add OK'))
print('header', codetools.designer_create_controller('FormController').endswith('FormController.h'))
print('wired', codetools.designer_wire('okButton', 'onClick'))
state = codetools.designer_state()
print('design', state['dirty'], 'okButton' in str(state), 'Gr\u00fc\u00dfe \U0001f600' in str(state), 'onOkButtonClick' in str(state))
try: codetools.designer_edit([{'op': 'delete', 'components': ['nobody']}], 'x')
except codetools.Error as e: print('refused', 'nothing was changed' in str(e))
print('finished')
)PY";
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"form = r'" + (folder / "form.newui").wstring() + L"'; exec(open(r'" + (root_ / "script.py").wstring() + L"', encoding='utf-8').read())");
    ASSERT_TRUE(waitFor([&]() {
        const std::string text = transcript(app);
        return text.find("\nfinished\n") != std::string::npos || text.find("Error") != std::string::npos;
    })) << transcript(app);
    const std::string text = transcript(app);
    for (const char* line : {"buttons True", "added ['okButton']", "header True", "wired onOkButtonClick", "design True True True True", "refused True", "finished"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << "\n" << text;
    }
    EXPECT_TRUE(fs::exists(header));

    app.chooseMenuItem("menuBar", "Edit", "Undo Last Class Edit");
    app.click("pythonConsoleInput");
    run(app, L"s = str(codetools.designer_state(path=form)); print('after', 'okButton' in s, 'FormController' in s, 'caption' in s)");
    EXPECT_TRUE(shows(app, "after False False True\n")) << transcript(app);
    EXPECT_FALSE(fs::exists(header));
}

// PY-4: the real debugger on the test program: breakpoints, stops, values, stepping, and the end.
TEST_F(ScriptingGui, AScriptDebugsAProgram) {
    std::ofstream(root_ / "script.py", std::ios::binary) << R"PY(
import codetools
with open(source) as f: lines = f.read().splitlines()
def at(mark): return next(i + 1 for i, line in enumerate(lines) if mark in line)
bp = codetools.debug_set_breakpoint(source, at('MARK_SUM'))
s = codetools.debug_start(exe, timeout=60)
print('stopped', s['state'], s['stop']['kind'], s['current']['line'] == at('MARK_SUM'), s['stack'][0]['function'])
print('stepped', codetools.debug_step_over(30)['current']['line'] == at('MARK_AFTER'))
print('sum', codetools.debug_evaluate('sum') == codetools.debug_evaluate('a + b'), 'sum' in [v['name'] for v in codetools.debug_locals()])
print('ran to', codetools.debug_run_to(source, at('MARK_LOCALS'), 30)['current']['line'] == at('MARK_LOCALS'))
print('breakpoints', [b['id'] for b in codetools.debug_breakpoints()] == [bp])
address = codetools.debug_registers()['rsp']
print('memory', len(codetools.debug_read_memory(address, 32)), codetools.debug_stack(1)[0]['index'])
e = codetools.debug_continue(30)
print('ended', e['state'], e['exitCode'])
codetools.debug_remove_breakpoint(bp)
print('spins', codetools.debug_start(exe, 'spin', timeout=2)['state'])
print('broke', codetools.debug_break(30)['state'], codetools.debug_stop()['state'])
for call in (lambda: codetools.debug_start(exe + '.no'), lambda: codetools.debug_locals(), lambda: codetools.debug_start()):
    try: print('no error', call())
    except codetools.Error as e: print('raised', e)
print('finished')
)PY";
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"exe = r'" + fs::path(DEBUG_FIXTURE_EXE).make_preferred().wstring() + L"'; source = r'" +
                 fs::path(DEBUG_FIXTURE_SOURCE).make_preferred().wstring() + L"'; exec(open(r'" + (root_ / "script.py").wstring() + L"').read())");
    ASSERT_TRUE(waitFor([&]() {
        const std::string text = transcript(app);
        return text.find("\nfinished\n") != std::string::npos || text.find("Error") != std::string::npos;
    }, std::chrono::seconds(90))) << transcript(app);
    const std::string text = transcript(app);
    for (const char* line : {"stopped paused breakpoint True", "stepped True", "sum True True", "ran to True", "breakpoints True", "memory 32 0",
                             "ended exited ", "spins running", "broke paused exited", "raised executable not found", "raised there is nothing to build here",
                             "finished"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << "\n" << text;
    }
    EXPECT_EQ(text.find("no error"), std::string::npos) << text;
}

// PY-4: debug_start() is F5: it builds the selected target first, and says so when that fails.
TEST_F(ScriptingGui, AScriptDebugsWhatTheFolderBuilds) {
    const fs::path folder = root_ / "folder";
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    write(folder / "CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write(folder / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write(folder / "main.cpp", "int main()\n{\n    int seven = 7;\n    return seven - 7;\n}\n");
    write(root_ / "script.py", R"PY(
import codetools
codetools.debug_set_breakpoint(main, 4)
s = codetools.debug_start(timeout=120)
print('stopped', s['state'], s['current']['line'], codetools.debug_evaluate('seven'))
print('ended', codetools.debug_continue(30)['exitCode'])
codetools.open(main).replace('seven - 7', 'eight')
try: print('no error', codetools.debug_start(timeout=120))
except codetools.Error as e: print('raised', e)
print('finished')
)PY");
    guitest::App app(CODETOOLS_EXE, arguments());
    open(app);
    run(app, L"main = r'" + (folder / "main.cpp").wstring() + L"'; exec(open(r'" + (root_ / "script.py").wstring() + L"').read())");
    ASSERT_TRUE(waitFor([&]() {
        const std::string text = transcript(app);
        return text.find("\nfinished\n") != std::string::npos || text.find("Error") != std::string::npos;
    }, std::chrono::seconds(90))) << transcript(app);
    const std::string text = transcript(app);
    for (const char* line : {"stopped paused 4 7\n", "ended 0\n", "raised not started, the build did not succeed\n"}) {
        EXPECT_NE(text.find(line), std::string::npos) << line << "\n" << text;
    }
}
