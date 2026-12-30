// Build Installer: winstaller's output read, winstaller.exe found, and real runs of the action (skipped without a built
// winstaller.exe or Visual Studio's C++ tools). Nothing is ever installed.
#include <build/bobbackend.h>
#include <build/devenv.h>
#include <build/installer.h>
#include <build/installerconfig.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace build;

namespace {

class TempFolder {
public:
    TempFolder() : root_(fs::canonical(fs::temp_directory_path()) / ("cppbuild installer " + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(path());
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(root_, ec);
    }
    fs::path path() const { return root_ / fs::u8path(u8"my \u017Capp"); }
    fs::path outside() const { return root_ / "outside"; }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((path() / name).parent_path());
        std::ofstream(path() / name, std::ios::binary) << text;
    }

private:
    fs::path root_;
};

fs::path builtWinstaller() {
    const fs::path out = fs::u8path(WINSTALLER_TEST_ROOT) / "out" / "ninja";
    std::error_code ec;
    for (const char* preset : {"ninja-release", "ninja-debug"}) {
        const fs::path exe = out / preset / "winstaller.exe";
        if (fs::is_regular_file(exe, ec)) {
            return exe;
        }
    }
    return {};
}

// The option, for one test.
struct WinstallerOption {
    explicit WinstallerOption(const fs::path& exe) { setWinstallerOption(exe); }
    ~WinstallerOption() { setWinstallerOption({}); }
};

std::string runInstaller(BuildSession& session) {
    std::string error;
    EXPECT_TRUE(session.start(Action::Installer, "", error)) << error;
    EXPECT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    std::size_t next = 0;
    std::string all;
    for (const std::string& line : session.output(session.status().firstLine, next)) {
        all += line + "\n";
    }
    return all;
}

std::vector<std::string> shippedFiles(const fs::path& winstaller, const fs::path& msi) {
    ProcessOptions options;
    options.args = {winstaller.u8string(), "inspect", msi.u8string()};
    std::vector<std::string> lines;
    std::string error;
    EXPECT_EQ(runAndCapture(options, lines, error), 0) << error;
    return lines;
}

bool anyHas(const std::vector<std::string>& lines, const std::string& part) {
    for (const std::string& line : lines) {
        if (line.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}

// No compiler, so fast. The variable is the one the IDE sets: CMake warns when nothing reads it.
const std::string kLists = "cmake_minimum_required(VERSION 3.20)\nproject(tiny NONE)\nset(unused \"${CMAKE_EXPORT_COMPILE_COMMANDS}\")\n";

const char* const kConfig = "{\n  id: \"com.example.winstallertest\",\n  name: \"Tiny\",\n  version: \"1.0.0\",\n  publisher: \"Example\",\n}\n";

} // namespace

TEST(Installer, WinstallersProblemsHaveTheirPlaceInTheConfig) {
    WinstallerOutputParser parser("C:\\p");
    const auto found = parser.feed(R"({"type":"diagnostic","severity":"error","code":"config","message":"unknown key \"x\"","file":"sub/installer.json5","line":3,"column":5})");
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].severity, Severity::Error);
    EXPECT_EQ(found[0].file, fs::path("C:\\p\\sub\\installer.json5"));
    EXPECT_EQ(found[0].line, 3u);
    EXPECT_EQ(found[0].column, 5u);
    EXPECT_EQ(found[0].code, "config");
    EXPECT_EQ(found[0].message, "unknown key \"x\"");
    EXPECT_EQ(found[0].tool, "winstaller");

    const auto note = parser.feed(R"({"type":"diagnostic","severity":"note","code":"unsigned","message":"not signed"})");
    ASSERT_EQ(note.size(), 1u);
    EXPECT_EQ(note[0].severity, Severity::Note);
    EXPECT_TRUE(note[0].file.empty());
    EXPECT_EQ(parser.feed(R"({"type":"diagnostic","severity":"warning","code":"w","message":"m","file":"D:\\q\\a.json5","line":1,"column":1})")[0].file, fs::path("D:\\q\\a.json5"));
    for (const char* other : {"", "text", "{", "{}", "[1]", R"({"type":"progress","step":"files"})", R"({"type":"result","exitCode":1})"}) {
        EXPECT_TRUE(parser.feed(other).empty()) << other;
    }
}

TEST(Installer, TheOutputIsForPeople) {
    const WinstallerOutputParser parser("C:\\p");
    EXPECT_EQ(parser.shown(R"({"type":"diagnostic","severity":"error","code":"config","message":"bad","file":"a.json5","line":3,"column":5})"), "a.json5(3,5): error: bad");
    EXPECT_EQ(parser.shown(R"({"type":"diagnostic","severity":"note","code":"unsigned","message":"not signed"})"), "winstaller: note: not signed");
    EXPECT_EQ(parser.shown(R"({"type":"progress","step":"package","file":"a.msi"})"), "Writing a.msi");
    EXPECT_EQ(parser.shown(R"({"type":"result","command":"build","exitCode":0,"output":"C:\\a.msi"})"), "Installer: C:\\a.msi");
    EXPECT_EQ(parser.shown(R"({"type":"result","command":"build","exitCode":1})"), std::nullopt);
    EXPECT_EQ(parser.shown("a crash message"), "a crash message");
}

TEST(Installer, WinstallerIsTheNamedOneElseBesideTheIdeElseOnPath) {
    TempFolder folder;
    folder.write("named/w.exe", "x");
    folder.write("own/winstaller.exe", "x");
    folder.write("path/winstaller.exe", "x");
    Environment env;
    env["PATH"] = (folder.path() / "path").u8string();
    std::string error;
    EXPECT_EQ(findWinstaller(folder.path() / "named/w.exe", folder.path() / "own", env, error), folder.path() / "named/w.exe");
    EXPECT_EQ(findWinstaller({}, folder.path() / "own", env, error), folder.path() / "own/winstaller.exe");
    EXPECT_EQ(findWinstaller({}, folder.path(), env, error), folder.path() / "path/winstaller.exe");
    EXPECT_EQ(error, "");
    EXPECT_TRUE(findWinstaller(folder.path() / "gone.exe", folder.path() / "own", env, error).empty()) << "a wrong setting isn't passed over";
    EXPECT_NE(error.find("gone.exe"), std::string::npos) << error;
    EXPECT_TRUE(findWinstaller({}, folder.path(), Environment(), error).empty());
    EXPECT_NE(error.find("Options"), std::string::npos) << error;
}

TEST(Installer, TheMsiIsNamedAfterTheFolder) {
    EXPECT_EQ(installerFiles("C:\\p\\app", "C:\\p\\app\\out").msi, fs::path("C:\\p\\app\\out\\installer\\app.msi"));
    EXPECT_EQ(installerFiles("C:\\p\\app.v2\\", "C:\\o").msi, fs::path("C:\\o\\installer\\app.v2.msi"));
    EXPECT_EQ(installerFiles("C:\\", "C:\\o").msi, fs::path("C:\\o\\installer\\installer.msi"));
}

TEST(Installer, ACMakeProjectBecomesAnMsi) {
    const fs::path winstaller = builtWinstaller();
    if (winstaller.empty() || findVisualStudio().empty()) {
        GTEST_SKIP() << "no built winstaller.exe, or no Visual Studio with the C++ tools";
    }
    const WinstallerOption option(winstaller);
    TempFolder folder;
    folder.write("CMakePresets.json", R"({"version": 3, "configurePresets": [{"name": "r", "generator": "Ninja", "binaryDir": "${sourceDir}/out",
        "cacheVariables": {"CMAKE_BUILD_TYPE": "Release"}}]})");
    folder.write("CMakeLists.txt", kLists);
    folder.write("hello.txt", "hello");
    BuildSession session(fs::temp_directory_path() / "cppbuild_tests_devenv.txt");
    session.setFolder(folder.path());
    const InstallerFiles files = installerFiles(folder.path(), session.binaryDir());

    std::string output = runInstaller(session);
    ASSERT_EQ(session.diagnostics().size(), 1u) << output;
    EXPECT_NE(session.diagnostics()[0].message.find("has no installer.json5"), std::string::npos) << output;

    folder.write("installer.json5", kConfig);
    output = runInstaller(session);
    ASSERT_EQ(session.diagnostics().size(), 1u) << output;
    EXPECT_NE(session.diagnostics()[0].message.find("install(TARGETS"), std::string::npos) << output;
    EXPECT_FALSE(fs::exists(files.msi));

    // The files arrive, and nothing a run before left in the stage.
    folder.write("CMakeLists.txt", kLists + "install(FILES hello.txt DESTINATION docs)\n");
    folder.write("out/installer/codetools-stage/old.txt", "old");
    output = runInstaller(session);
    ASSERT_TRUE(session.status().succeeded) << output;
    EXPECT_EQ(session.status().summary.rfind("Build Installer succeeded", 0), 0u) << session.status().summary;
    EXPECT_NE(output.find("Installer: " + files.msi.u8string()), std::string::npos) << output;
    EXPECT_EQ(output.find("{\"type\""), std::string::npos) << output;
    EXPECT_EQ(session.status().warnings, 0u) << output;
    ASSERT_TRUE(fs::exists(files.msi));
    const std::vector<std::string> listed = shippedFiles(winstaller, files.msi);
    EXPECT_TRUE(anyHas(listed, "docs/hello.txt"));
    EXPECT_FALSE(anyHas(listed, "old.txt"));

    // A mistake in the config: its place in Problems, and no MSI of an earlier run.
    folder.write("installer.json5", "{\n  id: \"com.example.winstallertest\",\n  name: \"Tiny\", version: \"1.0.0\", publisher: \"Example\",\n  shortcut: [],\n}\n");
    output = runInstaller(session);
    EXPECT_FALSE(session.status().succeeded);
    const std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_EQ(problems.size(), 1u) << output;
    EXPECT_EQ(problems[0].file, folder.path() / "installer.json5");
    EXPECT_EQ(problems[0].line, 4u);
    EXPECT_EQ(problems[0].column, 3u);
    EXPECT_NE(problems[0].message.find("shortcuts"), std::string::npos) << problems[0].message;
    EXPECT_FALSE(fs::exists(files.msi));

    // A rule that would write outside the stage is refused.
    folder.write("installer.json5", kConfig);
    folder.write("CMakeLists.txt", kLists + "install(FILES hello.txt DESTINATION \"" + folder.outside().generic_u8string() + "\")\n");
    output = runInstaller(session);
    EXPECT_FALSE(session.status().succeeded) << output;
    EXPECT_GE(session.status().errors, 1u) << output;
    EXPECT_FALSE(fs::exists(folder.outside())) << output;
}

TEST(Installer, TheProjectSaysWhereItsSettingsAre) {
    TempFolder folder;
    std::string error;
    const auto file = [&]() {
        error.clear();
        return installerConfigFile(folder.path(), error);
    };
    EXPECT_EQ(file(), folder.path() / "installer.json5");
    folder.write(".codetools/project.json5", "{\n  // mine\n  other: 1,\n}\n");
    EXPECT_EQ(file(), folder.path() / "installer.json5") << error;
    ASSERT_TRUE(setInstallerPlace(folder.path(), "ship/setup.json5", error)) << error;
    EXPECT_EQ(file(), folder.path() / "ship" / "setup.json5") << error;
    std::ifstream in(folder.path() / ".codetools/project.json5", std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    in.close();
    EXPECT_NE(text.find("// mine"), std::string::npos) << text;
    EXPECT_NE(text.find("other: 1"), std::string::npos) << text;

    for (const char* wrong : {"", "..", "../installer.json5", "a/../../installer.json5", "C:/x/installer.json5", "C:installer.json5", "/installer.json5",
                              "//server/share/installer.json5", "deploy", "installer.exe"}) {
        EXPECT_FALSE(setInstallerPlace(folder.path(), wrong, error)) << wrong;
        folder.write(".codetools/project.json5", std::string("{ installer: \"") + wrong + "\" }");
        EXPECT_TRUE(file().empty()) << wrong;
        EXPECT_NE(error, "") << wrong;
    }
    for (const char* wrong : {"{ installer: ", "{ installer: 5 }", "[]"}) {
        folder.write(".codetools/project.json5", wrong);
        EXPECT_TRUE(file().empty()) << wrong;
        EXPECT_NE(error.find("project.json5"), std::string::npos) << error;
    }
    EXPECT_FALSE(setInstallerPlace(folder.path(), "a.json5", error)) << "not an object";
}

TEST(Installer, TheSettingsCanBeElsewhereInTheProject) {
    const fs::path winstaller = builtWinstaller();
    if (winstaller.empty() || findVisualStudio().empty()) {
        GTEST_SKIP() << "no built winstaller.exe, or no Visual Studio with the C++ tools";
    }
    const WinstallerOption option(winstaller);
    TempFolder folder;
    folder.write("CMakePresets.json", R"({"version": 3, "configurePresets": [{"name": "r", "generator": "Ninja", "binaryDir": "${sourceDir}/out",
        "cacheVariables": {"CMAKE_BUILD_TYPE": "Release"}}]})");
    folder.write("CMakeLists.txt", kLists + "install(FILES a.txt DESTINATION .)\n");
    folder.write("a.txt", "a");
    folder.write(".codetools/project.json5", "{ installer: \"ship/setup.json5\" }");
    BuildSession session(fs::temp_directory_path() / "cppbuild_tests_devenv.txt");
    session.setFolder(folder.path());
    std::string output = runInstaller(session);
    ASSERT_EQ(session.diagnostics().size(), 1u) << output;
    EXPECT_NE(session.diagnostics()[0].message.find("has no ship/setup.json5"), std::string::npos) << output;

    folder.write("ship/setup.json5", kConfig);
    output = runInstaller(session);
    EXPECT_TRUE(session.status().succeeded) << output;
    EXPECT_TRUE(fs::exists(installerFiles(folder.path(), session.binaryDir()).msi));

    folder.write("ship/setup.json5", "{ shortcut: [] }");
    output = runInstaller(session);
    ASSERT_FALSE(session.diagnostics().empty()) << output;
    EXPECT_EQ(session.diagnostics()[0].file, folder.path() / "ship" / "setup.json5") << "Problems opens the right file";
}

TEST(Installer, TheVersionCanBeTheBuilds) {
    const fs::path winstaller = builtWinstaller();
    if (winstaller.empty() || findVisualStudio().empty()) {
        GTEST_SKIP() << "no built winstaller.exe, or no Visual Studio with the C++ tools";
    }
    const WinstallerOption option(winstaller);
    TempFolder folder;
    folder.write("CMakePresets.json", R"({"version": 3, "configurePresets": [{"name": "r", "generator": "Ninja", "binaryDir": "${sourceDir}/out",
        "cacheVariables": {"CMAKE_BUILD_TYPE": "Release"}}]})");
    folder.write("CMakeLists.txt", kLists + "install(FILES a.txt DESTINATION .)\ninstall(CODE \"file(WRITE \\\"${CMAKE_BINARY_DIR}/installer/version.txt\\\" 3.4.567)\")\n");
    folder.write("a.txt", "a");
    std::string config = kConfig;
    config.replace(config.find("1.0.0"), 5, "build");
    folder.write("installer.json5", config);
    BuildSession session(fs::temp_directory_path() / "cppbuild_tests_devenv.txt");
    session.setFolder(folder.path());
    const InstallerFiles files = installerFiles(folder.path(), session.binaryDir());
    std::string output = runInstaller(session);
    ASSERT_TRUE(session.status().succeeded) << output;
    EXPECT_TRUE(anyHas(shippedFiles(winstaller, files.msi), "3.4.567"));

    // No longer written: the one from the run before doesn't count.
    folder.write("CMakeLists.txt", kLists + "install(FILES a.txt DESTINATION .)\n");
    output = runInstaller(session);
    EXPECT_FALSE(session.status().succeeded) << output;
    ASSERT_EQ(session.diagnostics().size(), 1u) << output;
    EXPECT_NE(session.diagnostics()[0].message.find("the build gave none"), std::string::npos) << output;
    EXPECT_FALSE(fs::exists(files.msi));
}

// codetools' own installer, as Build > Build Installer makes it. Builds the preset "installer" and raises the build number in
// VERSION.state, so it runs only when asked for.
TEST(Installer, DISABLED_CodetoolsPacksItself) {
    const fs::path winstaller = builtWinstaller();
    ASSERT_FALSE(winstaller.empty());
    const WinstallerOption option(winstaller);
    BuildSession session(fs::temp_directory_path() / "cppbuild_tests_devenv.txt");
    session.setFolder(fs::u8path(CPPTOOLS_SOURCE_DIR));
    std::string error;
    ASSERT_TRUE(session.select("installer"));
    const InstallerFiles files = installerFiles(session.folder(), session.binaryDir());
    ASSERT_TRUE(session.start(Action::Installer, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(40)));
    std::string problems;
    for (const Diagnostic& d : session.diagnostics()) {
        problems += d.severity == Severity::Error ? d.message + "\n" : "";
    }
    ASSERT_TRUE(session.status().succeeded) << problems;
    const std::vector<std::string> listed = shippedFiles(winstaller, files.msi);
    for (const char* file : {"codetools.exe", "codetools_mcp.exe", "codetools_askpass.exe", "winstaller.exe", "libclang.dll", "dbgeng.dll", "vcruntime140.dll",
                             "Resources/mergeeditor.newui", "Resources/templates/console/template.json5", "claude/claude_panel.py", "python313.dll"}) {
        EXPECT_TRUE(anyHas(listed, file)) << file;
    }
    EXPECT_FALSE(anyHas(listed, "_tests.exe"));
    EXPECT_FALSE(anyHas(listed, "claude.exe")) << "the panel uses the user's own";
    EXPECT_FALSE(anyHas(listed, ".pdb"));
}

TEST(Installer, ADebugBuildGivesAWarning) {
    const fs::path winstaller = builtWinstaller();
    if (winstaller.empty() || findVisualStudio().empty()) {
        GTEST_SKIP() << "no built winstaller.exe, or no Visual Studio with the C++ tools";
    }
    const WinstallerOption option(winstaller);
    TempFolder folder;
    folder.write("CMakeLists.txt", kLists + "install(FILES a.txt DESTINATION .)\n");
    folder.write("a.txt", "a");
    folder.write("installer.json5", kConfig);
    BuildSession session(fs::temp_directory_path() / "cppbuild_tests_devenv.txt");
    session.setFolder(folder.path());
    ASSERT_EQ(session.selected(), "default-debug");
    const std::string output = runInstaller(session);
    EXPECT_TRUE(session.status().succeeded) << output;
    EXPECT_EQ(session.status().warnings, 1u) << output;
    EXPECT_NE(output.find("warning: this is a Debug build"), std::string::npos) << output;
}

TEST(Installer, ABobProjectShipsTheConfigsOwnSource) {
    TempFolder folder;
    const fs::path exe = folder.path() / "winstaller.exe";
    folder.write("winstaller.exe", "x");   // only planned, never run
    const WinstallerOption option(exe);
    folder.write("bob.json5", "{ targets: [{ name: \"app\", main: \"app.bob\" }] }");
    folder.write("app.bob", "program app, 0.1.0\n{\n    msg main: (args: array) -> int32 {\n        return 0;\n    }\n}\n");
    BobBackend backend(folder.path());
    ASSERT_FALSE(backend.choices().empty()) << backend.problem();
    std::vector<BuildStep> steps;
    std::string error;
    EXPECT_FALSE(backend.buildSteps(backend.choices().front().id, Action::Installer, "", steps, error));
    EXPECT_NE(error.find("has no installer.json5"), std::string::npos) << error;
    EXPECT_TRUE(steps.empty());

    folder.write("installer.json5", kConfig);
    ASSERT_TRUE(backend.buildSteps(backend.choices().front().id, Action::Installer, "", steps, error)) << error;
    ASSERT_FALSE(steps.empty());
    const std::vector<std::string>& last = steps.back().command;
    ASSERT_EQ(last.size(), 6u);
    EXPECT_EQ(last[0], exe.u8string());
    EXPECT_EQ(last[4], "--out") << "no --set source";
    EXPECT_TRUE(steps.back().parser != nullptr);
}

namespace {

InstallerConfig read(const std::wstring& text) {
    InstallerConfig config;
    std::string error;
    EXPECT_TRUE(readInstallerConfig(text, config, error)) << error;
    return config;
}

InstallerSettings tiny() {
    InstallerSettings s;
    s.id = "com.example.winstallertest";
    s.name = u8"\u017Bycie \"1\"";
    s.publisher = "Example";
    s.version = "1.0.0";
    s.program = "bin/tiny.exe";
    s.extension = ".tiny";
    s.typeName = "Tiny Document";
    return s;
}

} // namespace

TEST(InstallerConfigTest, ANewFileSaysWhatWasTyped) {
    InstallerSettings s = tiny();
    s.everyone = true;
    s.icon = "res\\tiny.ico";
    for (const char* shipped : {"", "out/release"}) {
        const std::wstring text = newInstallerConfig(s, shipped);
        const InstallerConfig config = read(text);
        EXPECT_TRUE(config.settings == s);
        EXPECT_TRUE(config.hasId);
        EXPECT_FALSE(config.ownShortcuts);
        EXPECT_FALSE(config.ownFileTypes);
        EXPECT_EQ(text.find(L"source:") != std::wstring::npos, *shipped != 0);
        EXPECT_EQ(changeInstallerConfig(text, config, s), text) << "nothing changed";
    }
}

TEST(InstallerConfigTest, AChangeKeepsCommentsAndOtherKeys) {
    const std::wstring source = L"{\r\n  // mine\r\n  id: 'com.example.a', name: \"A\", // the name\r\n  version: \"1.0.0\",\r\n  publisher: \"P\",\r\n"
                                L"  shortcuts: [\r\n    // the main one\r\n    { name: \"A\", target: \"bin/a.exe\" },\r\n  ],\r\n  path: [\"bin\"], // for the tools\r\n}\r\n";
    const InstallerConfig before = read(source);
    EXPECT_EQ(before.settings.program, "bin/a.exe");
    InstallerSettings after = before.settings;
    after.id = "com.example.other";   // the file has one: never changed
    after.version = "1.1.0";
    after.everyone = true;
    const std::optional<std::wstring> changed = changeInstallerConfig(source, before, after);
    ASSERT_TRUE(changed);
    std::wstring expected = source;
    expected.replace(expected.find(L"1.0.0"), 5, L"1.1.0");
    EXPECT_EQ(changed->substr(0, expected.find(L"path:")), expected.substr(0, expected.find(L"path:")));
    EXPECT_NE(changed->find(L"// for the tools"), std::wstring::npos);
    EXPECT_TRUE(read(*changed).settings.everyone);

    // The program's shortcut follows the app's name; its comment stays.
    after = before.settings;
    after.name = "B";
    after.program = "bin/b.exe";
    after.extension = ".b";
    after.typeName = "B file";
    const std::optional<std::wstring> renamed = changeInstallerConfig(source, before, after);
    ASSERT_TRUE(renamed);
    EXPECT_NE(renamed->find(L"// the main one"), std::wstring::npos) << fs::path(*renamed).u8string();
    const InstallerConfig now = read(*renamed);
    EXPECT_EQ(now.shortcutName, "B");
    EXPECT_TRUE(now.settings == after);

    // Taken out again.
    after.program.clear();
    after.extension.clear();
    after.typeName.clear();
    const std::optional<std::wstring> without = changeInstallerConfig(*renamed, now, after);
    ASSERT_TRUE(without);
    EXPECT_EQ(without->find(L"shortcuts"), std::wstring::npos);
    EXPECT_EQ(without->find(L"fileTypes"), std::wstring::npos);
}

TEST(InstallerConfigTest, WhatTheDialogCantShowIsLeftAlone) {
    const std::wstring source = L"{ id: \"\", name: \"A\", shortcuts: [{ name: \"A\", target: \"a.exe\" }, { name: \"B\", target: \"b.exe\" }],\n"
                                L"  fileTypes: [{ ext: \".a\", name: \"A\", open: \"a.exe\" }] }";
    const InstallerConfig config = read(source);
    EXPECT_TRUE(config.ownShortcuts);
    EXPECT_TRUE(config.ownFileTypes);
    EXPECT_FALSE(config.hasId) << "a starter config's empty id can still be typed";
    EXPECT_EQ(config.settings.program, "");
    InstallerSettings after = tiny();
    const std::optional<std::wstring> changed = changeInstallerConfig(source, config, after);
    ASSERT_TRUE(changed);
    EXPECT_NE(changed->find(L"{ name: \"B\", target: \"b.exe\" }"), std::wstring::npos);
    EXPECT_EQ(changed->find(L"tiny.exe"), std::wstring::npos);
    EXPECT_NE(changed->find(L"com.example.winstallertest"), std::wstring::npos);

    EXPECT_TRUE(read(L"{ shortcuts: [{ name: \"A\", target: \"a.exe\", in: \"startMenu\" }] }").ownShortcuts);
    EXPECT_TRUE(read(L"{ shortcuts: [{ name: \"A\", target: \"a.exe\" }], fileTypes: [{ ext: \".a\", name: \"A\", open: \"b.exe\" }] }").ownFileTypes);
    EXPECT_FALSE(read(L"{ shortcuts: [], fileTypes: [] }").ownShortcuts);

    InstallerConfig out;
    std::string error;
    for (const wchar_t* wrong : {L"{ id: ", L"[]", L"", L"{ name: 5 }"}) {
        EXPECT_FALSE(readInstallerConfig(wrong, out, error)) << fs::path(wrong).u8string();
        EXPECT_NE(error.find("installer.json5"), std::string::npos);
    }
}

TEST(InstallerConfigTest, SaysWhatIsWrongWithTheSettings) {
    const auto wrong = [](std::string InstallerSettings::*field, const std::string& value) {
        InstallerSettings s = tiny();
        s.name = "Tiny";
        s.*field = value;
        return checkInstallerSettings(s);
    };
    for (const char* id : {"", "a b", ".a", "a.", "a..b", "-a"}) {
        EXPECT_NE(wrong(&InstallerSettings::id, id), "") << id;
    }
    for (const char* version : {"", "1", "1.0", "1.0.0.0", "1..0", "1.0.x", "1.0.0."}) {
        EXPECT_NE(wrong(&InstallerSettings::version, version), "") << version;
    }
    EXPECT_EQ(wrong(&InstallerSettings::version, "build"), "");
    for (const char* program : {"", "tiny", ".exe", "C:\\tiny.exe", "/tiny.exe", "tiny.dll"}) {
        EXPECT_NE(wrong(&InstallerSettings::program, program), "") << program;
    }
    EXPECT_NE(wrong(&InstallerSettings::name, "a/b"), "");
    EXPECT_NE(wrong(&InstallerSettings::name, ""), "");
    EXPECT_NE(wrong(&InstallerSettings::publisher, ""), "");
    EXPECT_NE(wrong(&InstallerSettings::extension, "tiny"), "");
    EXPECT_NE(wrong(&InstallerSettings::extension, ""), "");
    EXPECT_NE(wrong(&InstallerSettings::typeName, ""), "");
    EXPECT_EQ(wrong(&InstallerSettings::program, "bin\\Tiny.EXE"), "");
}

TEST(InstallerConfigTest, WinstallerTakesWhatTheDialogWrites) {
    const fs::path winstaller = builtWinstaller();
    if (winstaller.empty()) {
        GTEST_SKIP() << "no built winstaller.exe";
    }
    TempFolder folder;
    InstallerSettings s = tiny();
    s.name = u8"\u017Bycie";
    folder.write("installer.json5", fs::path(newInstallerConfig(s, "out/release")).u8string());
    fs::create_directories(folder.path() / "out/release/bin");
    fs::copy_file(winstaller, folder.path() / "out/release/bin/tiny.exe");   // any real program
    folder.write("out/release/bin/tiny.pdb", "x");
    folder.write("out/release/installer/old.msi", "x");
    ProcessOptions options;
    options.args = {winstaller.u8string(), "build", (folder.path() / "installer.json5").u8string(), "--out", (folder.path() / "a.msi").u8string()};
    std::vector<std::string> lines;
    std::string error;
    ASSERT_EQ(runAndCapture(options, lines, error), 0) << (lines.empty() ? error : lines.front());
    const std::vector<std::string> listed = shippedFiles(winstaller, folder.path() / "a.msi");
    EXPECT_TRUE(anyHas(listed, "bin/tiny.exe"));
    EXPECT_FALSE(anyHas(listed, "tiny.pdb"));
    EXPECT_FALSE(anyHas(listed, "old.msi"));
}
