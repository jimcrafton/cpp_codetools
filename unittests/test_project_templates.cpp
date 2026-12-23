// New Project's templates (ide/ProjectTemplates.h): the shipped ones' files, placeholders, refusals, templates that are
// wrong; and real builds of what they make (skipped without Visual Studio's C++ tools, or a built bobc).
#include <ProjectTemplates.h>

#include <build/bobbackend.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <chrono>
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
    EXPECT_EQ(found, (Names{"Console app", "Static library", "bob program"}));
}

TEST(ProjectTemplates, EachOnesFiles) {
    const Names console = {".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "src/main.cpp"};
    EXPECT_EQ(names(files(shipped("Console app"), request("shapes", "C:\\p"))), console);
    EXPECT_EQ(names(files(shipped("Static library"), request("shapes", "C:\\p", true))),
              (Names{".clang-format", ".gitignore", "CMakeLists.txt", "CMakePresets.json", "include/shapes/shapes.h", "src/shapes.cpp",
                     "tests/CMakeLists.txt", "tests/shapes_tests.cpp"}));
    EXPECT_EQ(names(files(shipped("bob program"), request("shapes", "C:\\p"))), (Names{".gitignore", "bob.json5", "src/shapes.bob"}));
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
    EXPECT_NE(ticked.at("CMakeLists.txt").find("/W4>)\n\nadd_subdirectory(tests)\n"), std::string::npos) << ticked.at("CMakeLists.txt");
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
    folder.write("outside/template.json5", "{ name: \"x\", names: \"cmake\", open: \"../a\" }");
    folder.write("base/template.json5", "{ name: \"x\", names: \"cmake\", open: \"a\", base: \"../x\" }");
    folder.write("_shared/a.txt", "");
    std::vector<std::string> problems;
    const std::vector<ProjectTemplate> read = readTemplates(folder.path, problems);
    ASSERT_EQ(read.size(), 1u);
    EXPECT_EQ(read.front().name, "Mine") << "the user's own are read the same way";
    EXPECT_EQ(files(read.front(), request("a", "C:\\p")), (std::map<std::string, std::string>{{"a.txt", "a"}}));
    EXPECT_EQ(problems.size(), 6u);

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
                                     {"Static library", "my-lib", true, "out\\debug\\tests\\my-lib_tests.exe"}};
    std::vector<std::future<int>> running;
    for (const Case& c : cases) {
        NewProject project;
        std::string error;
        ASSERT_TRUE(newProjectFiles(shipped(c.from), request(c.name, folder.path, c.tests), project, error)) << error;
        ASSERT_TRUE(writeNewFiles(project.files, error)) << error;
        const std::string line = "cmd /c \"\"" + std::string(vcvars) + "\" >nul 2>nul && cd /d \"" + (folder.path / c.name).u8string() +
                                 "\" && (cmake --preset debug \"-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=" + (folder.path / "stub").generic_u8string() +
                                 "\" -DCMAKE_COMPILE_WARNING_AS_ERROR=ON && cmake --build --preset debug && " + c.runs + ") > log.txt 2>&1\"";
        running.push_back(std::async(std::launch::async, [line]() { return std::system(line.c_str()); }));
    }
    for (std::size_t i = 0; i < cases.size(); ++i) {
        EXPECT_EQ(running[i].get(), 0) << cases[i].name << "\n" << folder.read(std::string(cases[i].name) + "/log.txt");
    }
    EXPECT_NE(folder.read("plain/log.txt").find("Hello from plain"), std::string::npos);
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
