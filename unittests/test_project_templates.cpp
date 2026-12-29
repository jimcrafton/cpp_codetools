// New Project's templates (ide/ProjectTemplates.h): the shipped ones' files, placeholders, refusals, templates that are
// wrong; and real builds of what they make (skipped without Visual Studio's C++ tools, or a built bobc).
#include <ProjectTemplates.h>

#include <build/bobbackend.h>
#include <build/presets.h>
#include <build/process.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

struct Folder {
    fs::path path = fs::canonical(fs::temp_directory_path()) / ("np_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    Folder() { fs::create_directories(path); }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((path / name).parent_path());
        std::ofstream(path / name, std::ios::binary) << text;
    }
    std::string read(const std::string& name) const {
        std::ifstream in(path / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

std::vector<ProjectTemplate> shipped() {
    std::vector<std::string> problems;
    std::vector<ProjectTemplate> out = readTemplates(fs::u8path(IDE_TEST_TEMPLATES), problems);
    for (const std::string& problem : problems) {
        ADD_FAILURE() << problem;
    }
    return out;
}

ProjectTemplate shipped(const std::string& name) {
    for (const ProjectTemplate& t : shipped()) {
        if (t.name == name) {
            return t;
        }
    }
    throw std::runtime_error("no template " + name);
}

NewProjectRequest request(const std::string& name, const fs::path& location, bool option = false) {
    NewProjectRequest r;
    r.name = name;
    r.location = location;
    r.option = option;
    return r;
}

// Relative path -> text.
std::map<std::string, std::string> files(const ProjectTemplate& from, const NewProjectRequest& r) {
    NewProject project;
    std::string error;
    EXPECT_TRUE(newProjectFiles(from, r, project, error)) << error;
    std::map<std::string, std::string> out;
    for (const NewFileText& file : project.files) {
        out[file.path.lexically_relative(r.folder()).generic_u8string()] = file.text;
    }
    return out;
}

std::vector<std::string> names(const std::map<std::string, std::string>& files) {
    std::vector<std::string> out;
    for (const auto& [name, text] : files) {
        out.push_back(name);
    }
    return out;
}

using Names = std::vector<std::string>;

// The error a template of these files gives.
std::string errorOf(const Folder& folder, const std::string& description, const std::string& name, const std::string& text) {
    folder.write("t/template.json5", description);
    folder.write("t/" + name, text);
    std::vector<std::string> problems;
    const std::vector<ProjectTemplate> read = readTemplates(folder.path, problems);
    if (read.empty()) {
        return problems.empty() ? "" : problems.front();
    }
    NewProject project;
    std::string error;
    EXPECT_FALSE(newProjectFiles(read.front(), request("a", "C:\\p"), project, error));
    return error;
}

} // namespace

TEST(ProjectTemplates, TheShippedOnesInOrder) {
    Names found;
    for (const ProjectTemplate& t : shipped()) {
        found.push_back(t.name);
        EXPECT_FALSE(t.description.empty()) << t.name;
    }
    EXPECT_EQ(found, (Names{"Console app", "Static library", "Shared library", "bob program", "bob library", "C++ app + bob DLL", "newui app"}));
}

TEST(ProjectTemplates, EachOnesFiles) {
    const Names console = {".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "src/main.cpp"};
    EXPECT_EQ(names(files(shipped("Console app"), request("shapes", "C:\\p"))), console);
    EXPECT_EQ(names(files(shipped("Static library"), request("shapes", "C:\\p", true))),
              (Names{".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "include/shapes/shapes.h", "src/shapes.cpp",
                     "tests/CMakeLists.txt", "tests/shapes_tests.cpp"}));
    EXPECT_EQ(names(files(shipped("bob program"), request("shapes", "C:\\p"))), (Names{".gitignore", "bob.json5", "src/shapes.bob"}));
    EXPECT_EQ(names(files(shipped("bob library"), request("shapes", "C:\\p"))), (Names{".gitignore", "bob.json5", "src/shapes.bob", "src/shapes_app.bob"}));
    EXPECT_EQ(names(files(shipped("Shared library"), request("shapes", "C:\\p"))),
              (Names{".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "app/main.cpp", "include/shapes/shapes.h", "src/shapes.cpp"}));
    EXPECT_EQ(names(files(shipped("C++ app + bob DLL"), request("my-app", "C:\\p"))),
              (Names{".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "bob/my_app_lib.bob", "src/main.cpp"}));
    EXPECT_EQ(names(files(shipped("newui app"), request("shapes", "C:\\p"))),
              (Names{".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "Resources/mainwindow.newui", "src/main.cpp"}));
}

TEST(ProjectTemplates, TheNameGoesInTextAndNames) {
    const auto library = files(shipped("Static library"), request("my-lib", "C:\\p"));
    EXPECT_EQ(library.at("src/my-lib.cpp"), "#include <my-lib/my-lib.h>\n\nint my_lib_version()\n{\n    return 1;\n}\n") << "a C++ identifier where one is needed";
    for (const ProjectTemplate& t : shipped()) {
        for (const auto& [name, text] : files(t, request("shapes", "C:\\p", true))) {
            EXPECT_EQ(text.find("{{"), std::string::npos) << name;
            EXPECT_EQ(text.find('\r'), std::string::npos) << name;
        }
    }
    NewProject project;
    std::string error;
    ASSERT_TRUE(newProjectFiles(shipped("bob program"), request("shapes", "C:\\p"), project, error)) << error;
    EXPECT_EQ(project.open, fs::path("C:\\p\\shapes\\src\\shapes.bob"));
}

TEST(ProjectTemplates, TheTickAddsItsFolderAndLines) {
    const ProjectTemplate console = shipped("Console app");
    EXPECT_EQ(files(console, request("app", "C:\\p")).at("CMakeLists.txt").find("add_subdirectory"), std::string::npos);
    const auto ticked = files(console, request("app", "C:\\p", true));
    EXPECT_NE(ticked.at("CMakeLists.txt").find("DESTINATION bin)\n\nadd_subdirectory(tests)\n"), std::string::npos) << ticked.at("CMakeLists.txt");
    EXPECT_NE(ticked.at("tests/CMakeLists.txt").find("52eb8108c5bdec04579160ae17225d66034bd723"), std::string::npos);
    EXPECT_EQ(ticked.count("tests/app_tests.cpp"), 1u);
}

TEST(ProjectTemplates, RefusesNamesAndPlaces) {
    Folder folder;
    const ProjectTemplate console = shipped("Console app");
    const ProjectTemplate bob = shipped("bob program");
    EXPECT_EQ(checkNewProject(console, request("shapes", folder.path)), "");
    for (const char* bad : {"", "a/b", "..", "nul", "two words", "test", "a;b"}) {
        EXPECT_NE(checkNewProject(console, request(bad, folder.path)), "") << bad;
    }
    EXPECT_EQ(checkNewProject(console, request("my-app", folder.path)), "");
    EXPECT_NE(checkNewProject(bob, request("my-app", folder.path)), "") << "not a bob unit";
    EXPECT_NE(checkNewProject(bob, request("2d", folder.path)), "");
    EXPECT_NE(checkNewProject(console, request("gtest", folder.path, true)), "") << "GoogleTest's own target";

    EXPECT_NE(checkNewProject(console, request("a", "relative")), "");
    EXPECT_NE(checkNewProject(console, request("a", folder.path / "none")), "");
    EXPECT_NE(checkNewProject(console, request("a", "\\\\server\\share")).find("not on this computer"), std::string::npos);
    fs::create_directories(folder.path / "empty");
    EXPECT_EQ(checkNewProject(console, request("empty", folder.path)), "") << "an empty folder will do";
    folder.write("full/x.txt", "x");
    EXPECT_NE(checkNewProject(console, request("full", folder.path)), "");
    folder.write("file", "x");
    EXPECT_NE(checkNewProject(console, request("file", folder.path)), "");
}

TEST(ProjectTemplates, AWrongTemplateIsLeftOutWithWhy) {
    Folder folder;
    folder.write("good/template.json5", "{ name: \"Mine\", names: \"cmake\", open: \"a.txt\" }");
    folder.write("good/a.txt", "{{name}}");
    folder.write("empty/readme.txt", "");
    folder.write("broken/template.json5", "{ name: ");
    folder.write("types/template.json5", "{ name: 3 }");
    folder.write("nonames/template.json5", "{ name: \"x\", open: \"a\" }");
    folder.write("local/template.json5", "{ name: \"x\", names: \"cmake\", open: \"a\", local: { label: \"l\", variable: \"V\", files: [\"../a\"] } }");
    folder.write("outside/template.json5", "{ name: \"x\", names: \"cmake\", open: \"../a\" }");
    folder.write("base/template.json5", "{ name: \"x\", names: \"cmake\", open: \"a\", base: \"../x\" }");
    folder.write("_shared/a.txt", "");
    std::vector<std::string> problems;
    const std::vector<ProjectTemplate> read = readTemplates(folder.path, problems);
    ASSERT_EQ(read.size(), 1u);
    EXPECT_EQ(read.front().name, "Mine") << "the user's own are read the same way";
    EXPECT_EQ(files(read.front(), request("a", "C:\\p")), (std::map<std::string, std::string>{{"a.txt", "a"}}));
    EXPECT_EQ(problems.size(), 7u);

    problems.clear();
    EXPECT_TRUE(readTemplates(folder.path / "nowhere", problems).empty());
    EXPECT_TRUE(problems.empty()) << "no folder of one's own is fine";
}

TEST(ProjectTemplates, UnknownPlaceholdersAreRefusedOtherBracesKept) {
    const std::string description = "{ name: \"x\", names: \"cmake\", open: \"a.txt\" }";
    Folder folder;
    EXPECT_NE(errorOf(folder, description, "a.txt", "{{nmae}}").find("{{nmae}}"), std::string::npos);
    EXPECT_NE(errorOf(folder, description, "a.txt", "{{if tests}}x").find("{{if tests}}"), std::string::npos) << "it has no such option";
    EXPECT_NE(errorOf(folder, "{ name: \"x\", names: \"cmake\", open: \"b.txt\" }", "a.txt", "").find("b.txt"), std::string::npos);

    folder.write("t/template.json5", description);
    folder.write("t/a.txt", "int a[1][1] = {{1}}; {{{name}}} {{ name }}\r\n");
    std::vector<std::string> problems;
    const std::vector<ProjectTemplate> read = readTemplates(folder.path, problems);
    ASSERT_EQ(read.size(), 1u);
    EXPECT_EQ(files(read.front(), request("n", "C:\\p")).at("a.txt"), "int a[1][1] = {{1}}; {n} {{ name }}\n");
}

TEST(ProjectTemplates, TheCMakeOnesHaveADebugPresetFirst) {
    Folder folder;
    NewProject project;
    std::string error;
    ASSERT_TRUE(newProjectFiles(shipped("Console app"), request("app", folder.path), project, error)) << error;
    ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
    build::BuildSession session;
    session.setFolder(folder.path / "app");
    const std::vector<build::Choice> choices = session.choices();
    ASSERT_FALSE(choices.empty());
    EXPECT_EQ(choices.front().displayName, "Debug");
    EXPECT_EQ(session.selected(), choices.front().id);
    EXPECT_EQ(session.binaryDir(), folder.path / "app" / "out" / "debug");
}

TEST(ProjectTemplates, TheCMakeOnesConfigureBuildAndRun) {
    const char* const vcvars = "C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat";
    if (!fs::exists(vcvars)) {
        GTEST_SKIP() << "no Visual Studio";
    }
    Folder folder;
    // A stand-in for GoogleTest, given to FetchContent: nothing is downloaded.
    folder.write("stub/CMakeLists.txt", "add_library(gtest_main STATIC gtest_main.cpp)\ntarget_include_directories(gtest_main PUBLIC .)\n"
                                        "add_library(GTest::gtest_main ALIAS gtest_main)\n");
    folder.write("stub/gtest/gtest.h", "#pragma once\nextern int failures;\nvoid run();\n#define TEST(suite, name) void run()\n"
                                       "#define EXPECT_EQ(a, b) if ((a) != (b)) { ++failures; }\n");
    folder.write("stub/gtest_main.cpp", "#include <gtest/gtest.h>\nint failures = 0;\nint main() { run(); return failures; }\n");

    struct Case {
        const char* from;
        const char* name;
        bool tests;
        std::string runs;
    };
    const std::vector<Case> cases = {{"Console app", "plain", false, "out\\debug\\plain.exe"},
                                     {"Console app", "tested", true, "out\\debug\\tested.exe && out\\debug\\tests\\tested_tests.exe"},
                                     {"Static library", "my-lib", true, "out\\debug\\tests\\my-lib_tests.exe"},
                                     {"Shared library", "my-dll", true, "out\\debug\\my-dll_app.exe && out\\debug\\tests\\my-dll_tests.exe"}};
    std::vector<std::future<int>> running;
    for (const Case& c : cases) {
        NewProject project;
        std::string error;
        ASSERT_TRUE(newProjectFiles(shipped(c.from), request(c.name, folder.path, c.tests), project, error)) << error;
        ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
        const std::string line = "cmd /c \"\"" + std::string(vcvars) + "\" >nul 2>nul && cd /d \"" + (folder.path / c.name).u8string() +
                                 "\" && (cmake --preset debug \"-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=" + (folder.path / "stub").generic_u8string() +
                                 "\" -DCMAKE_COMPILE_WARNING_AS_ERROR=ON && cmake --build --preset debug && " + c.runs + " && cmake --install out/debug --prefix shipped) > log.txt 2>&1\"";
        running.push_back(std::async(std::launch::async, [line]() { return std::system(line.c_str()); }));
    }
    for (std::size_t i = 0; i < cases.size(); ++i) {
        EXPECT_EQ(running[i].get(), 0) << cases[i].name << "\n" << folder.read(std::string(cases[i].name) + "/log.txt");
    }
    EXPECT_NE(folder.read("plain/log.txt").find("Hello from plain"), std::string::npos);

    // What Build Installer would ship: the program with its DLLs and the C++ runtime, no tests and no import library.
    const auto shipped = [&folder](const std::string& name) {
        Names found;
        for (const fs::directory_entry& e : fs::recursive_directory_iterator(folder.path / name / "shipped")) {
            const std::string file = e.path().lexically_relative(folder.path / name / "shipped").generic_u8string();
            if (!e.is_directory() && file.rfind("bin/msvcp140", 0) != 0 && file.rfind("bin/vcruntime140", 0) != 0 && file.rfind("bin/concrt140", 0) != 0) {
                found.push_back(file);
            }
        }
        std::sort(found.begin(), found.end());
        return found;
    };
    EXPECT_EQ(shipped("plain"), (Names{"bin/plain.exe"}));
    EXPECT_EQ(shipped("tested"), (Names{"bin/tested.exe"}));
    EXPECT_EQ(shipped("my-dll"), (Names{"bin/my-dll.dll", "bin/my-dll_app.exe"}));
    EXPECT_TRUE(fs::exists(folder.path / "plain/shipped/bin/vcruntime140.dll"));
}

TEST(ProjectTemplates, AFolderOfOnesOwnIsCheckedAndGoesInTheUserPresets) {
    Folder folder;
    const ProjectTemplate newui = shipped("newui app");
    NewProjectRequest r = request("app", folder.path);
    EXPECT_EQ(checkNewProject(newui, r), "") << "none is fine";
    EXPECT_NE(checkNewProject(newui, request("newui", folder.path)), "") << "newui's own target";
    EXPECT_NE(checkNewProject(newui, request("Sketch", folder.path)), "") << "a demo of newui's";
    r.local = "relative";
    EXPECT_NE(checkNewProject(newui, r), "");
    r.local = "\\\\server\\newui";
    EXPECT_NE(checkNewProject(newui, r).find("not on this computer"), std::string::npos);
    r.local = folder.path;
    EXPECT_NE(checkNewProject(newui, r).find("has no include/newui/newui.h"), std::string::npos);
    folder.write("my $ui/include/newui/newui.h", "");
    r.local = folder.path / "my $ui";
    EXPECT_EQ(checkNewProject(newui, r), "");

    NewProject project;
    std::string error;
    ASSERT_TRUE(newProjectFiles(newui, r, project, error)) << error;
    EXPECT_EQ(project.preset, "debug-local");
    EXPECT_EQ(project.target, "app");
    ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
    const build::Presets presets = build::loadPresets(folder.path / "app");
    EXPECT_TRUE(presets.errors.empty());
    const build::ConfigurePreset* local = presets.findConfigure("debug-local");
    ASSERT_NE(local, nullptr);
    EXPECT_TRUE(local->user);
    EXPECT_EQ(local->displayName, "Debug (local)");
    EXPECT_EQ(build::expandMacros(local->cacheVariables.at("FETCHCONTENT_SOURCE_DIR_NEWUI"), folder.path / "app", "debug-local", "Ninja", folder.path / "app"),
              (folder.path / "my $ui").generic_u8string());
    EXPECT_EQ(local->cacheVariables.at("CMAKE_BUILD_TYPE"), "Debug");
    EXPECT_NE(presets.findBuild("release-local"), nullptr);
    EXPECT_NE(folder.read("app/.gitignore").find("CMakeUserPresets.json"), std::string::npos);
    for (const NewFileText& file : project.files) {
        if (file.path.filename() != "CMakeUserPresets.json") {
            EXPECT_EQ(file.text.find("my $ui"), std::string::npos) << file.path;
        }
    }
}

// The C++ app with a bob DLL builds and runs; the newui app configures against this repository's newui.
TEST(ProjectTemplates, TheOnesWithAFolderOfOnesOwnConfigure) {
    const char* const vcvars = "C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat";
    if (!fs::exists(vcvars)) {
        GTEST_SKIP() << "no Visual Studio";
    }
    Folder folder;
    struct Case {
        const char* from;
        const char* name;
        fs::path local;
        std::string then;
    };
    const std::vector<Case> cases = {{"C++ app + bob DLL", "my-app", fs::u8path(BOB_TEST_ROOT), " && cmake --build --preset debug-local && out\\debug-local\\my-app.exe && cmake --install out/debug-local --prefix shipped"},
                                     {"newui app", "window", fs::u8path(NEWUI_TEST_ROOT), ""}};
    std::vector<std::pair<std::string, std::future<int>>> running;
    for (const Case& c : cases) {
        NewProjectRequest r = request(c.name, folder.path);
        r.local = c.local;
        if (const std::string problem = checkNewProject(shipped(c.from), r); !problem.empty()) {
            std::printf("%s left out: %s\n", c.from, problem.c_str());   // no built bobc here
            continue;
        }
        NewProject project;
        std::string error;
        ASSERT_TRUE(newProjectFiles(shipped(c.from), r, project, error)) << error;
        ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
        const std::string line = "cmd /c \"\"" + std::string(vcvars) + "\" >nul 2>nul && cd /d \"" + (folder.path / c.name).u8string() +
                                 "\" && (cmake --preset debug-local" + c.then + ") > log.txt 2>&1\"";
        running.emplace_back(c.name, std::async(std::launch::async, [line]() { return std::system(line.c_str()); }));
    }
    for (auto& [name, result] : running) {
        EXPECT_EQ(result.get(), 0) << name << "\n" << folder.read(name + "/log.txt");
        if (name == "my-app") {
            EXPECT_NE(folder.read("my-app/log.txt").find("bob says 1"), std::string::npos) << folder.read("my-app/log.txt");
            EXPECT_TRUE(fs::exists(folder.path / "my-app/shipped/bin/my-app.exe"));
            EXPECT_TRUE(fs::exists(folder.path / "my-app/shipped/bin/my_app_lib.dll"));
        }
    }
}

TEST(ProjectTemplates, TheBobLibraryIsOneDllTheProgramLoads) {
    const fs::path root = fs::u8path(BOB_TEST_ROOT);
    std::error_code ec;
    if (!fs::exists(root / "out/build/x64-release/bin/bobc.exe", ec) && !fs::exists(root / "out/build/x64-debug/bin/bobc.exe", ec)) {
        GTEST_SKIP() << "no built bobc";
    }
    Folder folder;
    NewProject project;
    std::string error;
    ASSERT_TRUE(newProjectFiles(shipped("bob library"), request("greet", folder.path), project, error)) << error;
    ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
    build::setBobToolOptions({root, {}, {}});
    build::BuildSession session;
    session.setFolder(folder.path / "greet");
    const auto built = [&](const std::string& target) {
        std::string why;
        EXPECT_TRUE(session.start(build::Action::Build, target, why)) << why;
        EXPECT_TRUE(session.waitIdle(std::chrono::minutes(1)));
        std::size_t next = 0;
        std::string output;
        for (const std::string& line : session.output(session.status().firstLine, next)) {
            output += line + "\n";
        }
        EXPECT_TRUE(session.status().succeeded) << output;
        return output;
    };
    const std::string first = built("greet_app");   // the program alone brings its library
    const fs::path out = session.outputOf("greet_app").parent_path();
    EXPECT_NE(first.find("--dll=bob"), std::string::npos) << first;
    EXPECT_TRUE(fs::exists(out / "greet.dll"));
    const auto run = [&out]() {
        build::ProcessOptions options;
        options.args = {(out / "greet_app.exe").u8string()};
        std::vector<std::string> lines;
        std::string why;
        EXPECT_EQ(build::runAndCapture(options, lines, why), 0) << why;
        return lines;
    };
    EXPECT_EQ(run(), Names{"greet 1"});
    EXPECT_NE(built("all").find("up to date"), std::string::npos) << "the library is not built a second way";

    // Both the library and what links it are built again, in either order of asking.
    std::string text = folder.read("greet/src/greet.bob");
    text.replace(text.find("return 1"), 8, "return 2");
    folder.write("greet/src/greet.bob", text);
    fs::last_write_time(folder.path / "greet/src/greet.bob", fs::last_write_time(out / "greet_app.exe") + std::chrono::seconds(2));
    const std::string again = built("all");
    EXPECT_NE(again.find("greet_app.bob"), std::string::npos) << again;
    EXPECT_EQ(run(), Names{"greet 2"});
    ASSERT_TRUE(session.start(build::Action::Clean, "greet_app", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(1)));
    EXPECT_FALSE(fs::exists(out / "greet.lib")) << "Clean takes the library's files too";
}

TEST(ProjectTemplates, TheBobOneBuilds) {
    const fs::path root = fs::u8path(BOB_TEST_ROOT);
    std::error_code ec;
    if (!fs::exists(root / "out/build/x64-release/bin/bobc.exe", ec) && !fs::exists(root / "out/build/x64-debug/bin/bobc.exe", ec)) {
        GTEST_SKIP() << "no built bobc";
    }
    Folder folder;
    NewProject project;
    std::string error;
    ASSERT_TRUE(newProjectFiles(shipped("bob program"), request("hello", folder.path), project, error)) << error;
    ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
    build::setBobToolOptions({root, {}, {}});
    build::BuildSession session;
    session.setFolder(folder.path / "hello");
    ASSERT_TRUE(session.start(build::Action::Build, "all", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(1)));
    std::size_t next = 0;
    std::string output;
    for (const std::string& line : session.output(0, next)) {
        output += line + "\n";
    }
    EXPECT_TRUE(session.status().succeeded) << output;
    EXPECT_TRUE(fs::exists(session.outputOf("hello"))) << output;
}
