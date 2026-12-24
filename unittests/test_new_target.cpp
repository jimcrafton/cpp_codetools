// cmakemodel's Add Target planner (include/cmakemodel/newtarget.h): the text each kind gets, where it goes, what is refused,
// and a real configure and build of all four kinds (skipped without Visual Studio's C++ tools).
#include <cmakemodel/fileapi.h>
#include <cmakemodel/newtarget.h>
#include <lex/utf8.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>

using namespace cmakemodel;
namespace fs = std::filesystem;

namespace
{
    class Folder
    {
    public:
        Folder()
        {
            path_ = fs::canonical(fs::temp_directory_path()) / ("new_target_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
            fs::create_directories(path_);
        }
        ~Folder()
        {
            std::error_code ignored;
            fs::remove_all(path_, ignored);
        }
        const fs::path& path() const { return path_; }
        void write(const std::string& name, const std::string& text) const
        {
            fs::create_directories((path_ / name).parent_path());
            std::ofstream(path_ / name, std::ios::binary) << text;
        }
        std::string read(const std::string& name) const
        {
            std::ifstream in(path_ / name, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }
        // What the IDE does with a plan.
        void apply(const ProjectPlan& plan) const
        {
            ASSERT_EQ(plan.refused, "");
            for (const NewFile& file : plan.files)
            {
                fs::create_directories(file.path.parent_path());
                std::ofstream(file.path, std::ios::binary) << file.text;
            }
            for (const FileEdits& file : plan.edits)
            {
                std::wstring text = readCMakeFile(file.path).value_or(L"");
                ASSERT_TRUE(applyEdits(text, file.edits));
                std::ofstream(file.path, std::ios::binary) << lex::wideToUtf8(text);
            }
        }

    private:
        fs::path path_;
    };

    Target target(const std::string& name, TargetType type, ProductKind kind, const std::string& file, int line)
    {
        Target t;
        t.name = name;
        t.type = type;
        t.kind = kind;
        t.directory = fs::path(file).parent_path().generic_u8string();
        t.defined = {file, line, type == TargetType::Executable ? "add_executable" : "add_library"};
        return t;
    }

    Target library(const std::string& name, const std::string& file, int line)
    {
        return target(name, TargetType::StaticLibrary, ProductKind::Library, file, line);
    }

    Model modelOf(const Folder& folder, std::vector<Target> targets = {})
    {
        Model model;
        model.sourceDir = folder.path().generic_u8string();
        model.buildDir = (folder.path() / "out").generic_u8string();
        model.targets = std::move(targets);
        return model;
    }

    NewTarget wanted(const Model& model, NewTargetKind kind, const std::string& name)
    {
        return {kind, name, folderForNewTarget(model, kind, name)};
    }

    std::string fileText(const ProjectPlan& plan, const std::string& name)
    {
        for (const NewFile& file : plan.files)
        {
            if (file.path.filename() == name)
            {
                return file.text;
            }
        }
        return "<no " + name + ">";
    }

    const char* const kRoot = "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\n";
}

TEST(NewTargetPlan, AProgramGetsAFolderOfItsOwnAndTheRootAddsIt)
{
    Folder folder;
    folder.write("CMakeLists.txt", std::string(kRoot) + "add_library(core core.cpp)\n\n# the end\n");
    const Model model = modelOf(folder, {library("core", "CMakeLists.txt", 3)});
    const ProjectPlan plan = planNewTarget(model, wanted(model, NewTargetKind::Executable, "app"));
    ASSERT_EQ(plan.refused, "");
    EXPECT_EQ(plan.open, folder.path() / "app" / "main.cpp");
    EXPECT_EQ(fileText(plan, "CMakeLists.txt"), "add_executable(app\n    main.cpp)\n");
    EXPECT_FALSE(fs::exists(folder.path() / "app")) << "a plan writes nothing";
    folder.apply(plan);
    EXPECT_EQ(folder.read("CMakeLists.txt"), std::string(kRoot) + "add_library(core core.cpp)\nadd_subdirectory(app)\n\n# the end\n");
}

TEST(NewTargetPlan, EachKindsText)
{
    Folder folder;
    folder.write("CMakeLists.txt", kRoot);
    const Model model = modelOf(folder);
    const ProjectPlan fixed = planNewTarget(model, wanted(model, NewTargetKind::StaticLibrary, "my-lib"));
    EXPECT_EQ(fileText(fixed, "CMakeLists.txt"), "add_library(my-lib STATIC\n    my-lib.cpp\n    my-lib.h)\n"
                                                 "target_include_directories(my-lib PUBLIC \"${CMAKE_CURRENT_SOURCE_DIR}\")\n");
    EXPECT_EQ(fileText(fixed, "my-lib.h"), "#pragma once\n\nint my_lib_version();\n");
    EXPECT_NE(fileText(planNewTarget(model, wanted(model, NewTargetKind::SharedLibrary, "dyn")), "CMakeLists.txt").find("WINDOWS_EXPORT_ALL_SYMBOLS ON"),
              std::string::npos);
    const ProjectPlan test = planNewTarget(model, wanted(model, NewTargetKind::GoogleTest, "geo_tests"));
    EXPECT_NE(fileText(test, "geo_tests.cpp").find("TEST(GeoTests, Works)"), std::string::npos);
    EXPECT_NE(fileText(test, "CMakeLists.txt").find("cxx_std_17"), std::string::npos);
}

TEST(NewTargetPlan, ATestLinksTheProjectsOwnGoogleTestAndDownloadsOneOnlyWithoutIt)
{
    Folder folder;
    folder.write("CMakeLists.txt", kRoot);
    const auto text = [&](const Model& model) { return fileText(planNewTarget(model, wanted(model, NewTargetKind::GoogleTest, "t")), "CMakeLists.txt"); };

    const Model none = modelOf(folder);
    EXPECT_FALSE(hasGoogleTest(none));
    EXPECT_NE(text(none).find("FetchContent_MakeAvailable(googletest)"), std::string::npos);
    EXPECT_NE(text(none).find("GTest::gtest_main)"), std::string::npos);

    const Model own = modelOf(folder, {library("gtest_main", "3rdparty/gtest/CMakeLists.txt", 3)});
    EXPECT_TRUE(hasGoogleTest(own));
    EXPECT_EQ(text(own).find("FetchContent"), std::string::npos);
    EXPECT_NE(text(own).find("PRIVATE gtest_main)"), std::string::npos);

    Target tests = target("old_tests", TargetType::Executable, ProductKind::Test, "CMakeLists.txt", 3);
    tests.links.push_back({LinkKind::Imported, "GTest::gtest_main", {}});
    const Model installed = modelOf(folder, {tests});
    EXPECT_NE(text(installed).find("find_package(GTest REQUIRED)"), std::string::npos);
    EXPECT_EQ(text(installed).find("FetchContent"), std::string::npos);
}

TEST(NewTargetPlan, ANewTargetGoesBesideTheOthersOfItsKind)
{
    Folder folder;
    const Model model = modelOf(folder, {library("a", "libs/a/CMakeLists.txt", 1), library("b", "libs/b/CMakeLists.txt", 1),
                                         library("dep", "3rdparty/dep/CMakeLists.txt", 1),
                                         library("fetched", (folder.path() / "out/_deps/x/CMakeLists.txt").generic_u8string(), 1),
                                         target("t1", TargetType::Executable, ProductKind::Test, "tests/CMakeLists.txt", 1),
                                         target("t2", TargetType::Executable, ProductKind::Test, "tests/CMakeLists.txt", 5)});
    EXPECT_EQ(folderForNewTarget(model, NewTargetKind::StaticLibrary, "n"), folder.path() / "libs" / "n") << "each has a folder of its own there";
    EXPECT_EQ(folderForNewTarget(model, NewTargetKind::GoogleTest, "n"), folder.path() / "tests" / "n") << "one file declares several";
    EXPECT_EQ(folderForNewTarget(model, NewTargetKind::Executable, "n"), folder.path() / "n") << "none yet";
    EXPECT_FALSE(isExternal(model, model.targets[0]));
    EXPECT_TRUE(isExternal(model, model.targets[2]));
    EXPECT_TRUE(isExternal(model, model.targets[3]));
}

TEST(NewTargetPlan, TheNearestCMakeListsTheProjectReadsAddsTheFolder)
{
    Folder folder;
    folder.write("CMakeLists.txt", std::string(kRoot) + "add_subdirectory(libs)\n");
    folder.write("libs/CMakeLists.txt", "# nothing yet\n");
    folder.write("old/CMakeLists.txt", "add_library(old old.cpp)\n");
    const Model model = modelOf(folder);
    ProjectPlan plan = planNewTarget(model, {NewTargetKind::StaticLibrary, "n", folder.path() / "libs" / "n"});
    ASSERT_EQ(plan.refused, "");
    EXPECT_EQ(plan.edits.at(0).path, folder.path() / "libs" / "CMakeLists.txt");

    plan = planNewTarget(model, {NewTargetKind::StaticLibrary, "n", folder.path() / "old" / "n"});
    ASSERT_EQ(plan.refused, "");
    EXPECT_EQ(plan.edits.at(0).path, folder.path() / "CMakeLists.txt") << "nothing reads old/CMakeLists.txt";
    EXPECT_NE(plan.edits.at(0).edits.at(0).text.find(L"add_subdirectory(old/n)"), std::wstring::npos);
}

TEST(NewTargetPlan, AddSubdirectoryGoesAfterTheBlockTheLastTargetIsIn)
{
    const auto after = [](std::wstring text) {
        const EditPlan plan = CMakeFileEditor(text).addSubdirectory(L"n");
        return plan.status == EditStatus::Changed && applyEdits(text, plan.edits) ? text : L"<" + plan.reason + L">";
    };
    EXPECT_EQ(after(L"if(A)\n  add_library(a a.cpp)\nelse()\n  add_library(b b.cpp)\nendif()\nset(x 1)\n"),
              L"if(A)\n  add_library(a a.cpp)\nelse()\n  add_library(b b.cpp)\nendif()\nadd_subdirectory(n)\nset(x 1)\n");
    EXPECT_EQ(after(L"project(p)"), L"project(p)\nadd_subdirectory(n)\n") << "no newline at the end";
    EXPECT_EQ(after(L"project(p)\r\nadd_subdirectory(a)\r\n"), L"project(p)\r\nadd_subdirectory(a)\r\nadd_subdirectory(n)\r\n");
    EXPECT_EQ(after(L"add_library(a a.cpp"  L"\n").front(), L'<') << "does not parse";
}

TEST(NewTargetPlan, WhatCantBeAddedIsRefusedWithAReason)
{
    Folder folder;
    folder.write("CMakeLists.txt", kRoot);
    folder.write("taken/keep.txt", "");
    const Model model = modelOf(folder, {library("Core", "CMakeLists.txt", 3)});
    for (const char* bad : {"", "a b", "-x", ".x", "a/b", "x.", "all", "Test", "ALL_BUILD", "core"})
    {
        EXPECT_NE(checkTargetName(model, bad), "") << bad;
    }
    for (const char* good : {"app", "my-app", "app2", "_x", "a.b", "c++x"})
    {
        EXPECT_EQ(checkTargetName(model, good), "") << good;
    }
    const auto refusal = [&](const fs::path& at) { return planNewTarget(model, {NewTargetKind::Executable, "n", at}).refused; };
    EXPECT_NE(refusal(folder.path() / "taken").find("already there"), std::string::npos);
    EXPECT_NE(refusal(folder.path().parent_path() / "elsewhere").find("not in the project"), std::string::npos);
    EXPECT_NE(refusal(folder.path() / ".." / "elsewhere"), "");
    EXPECT_NE(refusal(folder.path()), "");
    folder.write("CMakeLists.txt", "project(tiny CXX\n");
    EXPECT_NE(refusal(folder.path() / "n"), "") << "it does not parse";
}

TEST(NewTargetPlan, OnlyLibrariesThatCanBeLinkedAreOffered)
{
    Folder folder;
    Target app = target("app", TargetType::Executable, ProductKind::Application, "CMakeLists.txt", 3);
    Target top = library("top", "CMakeLists.txt", 4);
    Target mid = library("mid", "CMakeLists.txt", 5);
    Target base = library("Base", "CMakeLists.txt", 6);
    top.links.push_back({LinkKind::Target, "mid", {}});
    mid.links.push_back({LinkKind::Target, "Base", {}});
    app.links.push_back({LinkKind::Target, "top", {}});
    const Model model = modelOf(folder, {app, top, mid, base, library("dep", "3rdparty/dep/CMakeLists.txt", 1)});
    using Names = std::vector<std::string>;
    EXPECT_EQ(linkableLibraries(model, "app"), (Names{"Base", "mid"}));
    EXPECT_EQ(linkableLibraries(model, "Base"), Names{}) << "both need it";
    folder.write("CMakeLists.txt", std::string(kRoot) + "add_executable(app a.cpp)\nadd_library(top t.cpp)\nadd_library(mid m.cpp)\nadd_library(Base b.cpp)\n");
    EXPECT_NE(planNewLink(model, "Base", "top").refused.find("needs Base"), std::string::npos);
    EXPECT_NE(planNewLink(model, "Base", "Base").refused, "");
    EXPECT_NE(planNewLink(model, "top", "app").refused.find("not a library"), std::string::npos);
    EXPECT_NE(planNewLink(model, "app", "a;b").refused, "");
    EXPECT_NE(planNewLink(model, "app", "-lfoo").refused, "");
    folder.apply(planNewLink(model, "app", "ws2_32"));
    EXPECT_NE(folder.read("CMakeLists.txt").find("add_executable(app a.cpp)\ntarget_link_libraries(app PRIVATE ws2_32)\n"), std::string::npos);
}

TEST(NewTargetPlan, AProgramThatLinksASharedLibraryGetsItsDllCopied)
{
    Folder folder;
    folder.write("CMakeLists.txt", std::string(kRoot) + "add_executable(app a.cpp)\nadd_library(dyn SHARED d.cpp)\n");
    Target app = target("app", TargetType::Executable, ProductKind::Application, "CMakeLists.txt", 3);
    Target dyn = target("dyn", TargetType::SharedLibrary, ProductKind::Library, "CMakeLists.txt", 4);
    app.artifacts = {"app/app.exe"};
    dyn.artifacts = {"dyn/dyn.lib", "dyn/dyn.dll"};
    const ProjectPlan plan = planNewLink(modelOf(folder, {app, dyn}), "app", "dyn");
    folder.apply(plan);
    EXPECT_EQ(plan.edits.at(0).edits.size(), 1u) << "one undo step";
    const std::string text = folder.read("CMakeLists.txt");
    const std::size_t link = text.find("target_link_libraries(app PRIVATE dyn)\nadd_custom_command(TARGET app POST_BUILD");
    EXPECT_NE(link, std::string::npos) << text;
    EXPECT_LT(link, text.find("add_library(dyn")) << text;

    folder.write("CMakeLists.txt", std::string(kRoot) + "add_executable(app a.cpp)\nadd_library(dyn SHARED d.cpp)\n");
    dyn.artifacts = {"app/dyn.dll"};
    folder.apply(planNewLink(modelOf(folder, {app, dyn}), "app", "dyn"));
    EXPECT_EQ(folder.read("CMakeLists.txt").find("add_custom_command"), std::string::npos) << "built side by side already";
}

TEST(NewTargetPlan, ARealProjectWithEachKindConfiguresBuildsAndRuns)
{
    const char* const vcvars = "C:\\Program Files\\Microsoft Visual Studio\\18\\Community\\VC\\Auxiliary\\Build\\vcvars64.bat";
    if (!fs::exists(vcvars))
    {
        GTEST_SKIP() << "no Visual Studio";
    }
    Folder folder;
    // A stand-in for GoogleTest: nothing is downloaded.
    folder.write("CMakeLists.txt", std::string(kRoot) + "add_library(gtest_main STATIC stub/gtest_main.cpp)\ntarget_include_directories(gtest_main PUBLIC stub)\n");
    folder.write("stub/gtest/gtest.h", "#pragma once\nextern int failures;\nvoid run();\n#define TEST(suite, name) void run()\n"
                                       "#define EXPECT_EQ(a, b) if ((a) != (b)) { ++failures; }\n");
    folder.write("stub/gtest_main.cpp", "#include <gtest/gtest.h>\nint failures = 0;\nint main() { run(); return failures; }\n");
    const std::string build = (folder.path() / "out").u8string();
    const auto run = [&](const std::string& commands) {
        const std::string line = "cmd /c \"\"" + std::string(vcvars) + "\" >nul 2>nul && cd /d \"" + folder.path().u8string() + "\" && (" + commands + ") > log.txt 2>&1\"";
        return std::system(line.c_str());
    };
    std::string error;
    fs::create_directories(build);
    ASSERT_TRUE(requestQueries(build, &error)) << error;
    const std::string configure = "cmake -S . -B out -G Ninja -DCMAKE_BUILD_TYPE=Debug";
    ASSERT_EQ(run(configure), 0) << folder.read("log.txt");
    LoadResult loaded = loadFileApi(build, "Debug");
    ASSERT_TRUE(loaded.ok()) << loaded.error;
    EXPECT_TRUE(hasGoogleTest(loaded.model));

    const std::vector<std::pair<NewTargetKind, std::string>> kinds = {{NewTargetKind::Executable, "app"}, {NewTargetKind::StaticLibrary, "fixed"},
                                                                      {NewTargetKind::SharedLibrary, "dyn"}, {NewTargetKind::GoogleTest, "app_tests"}};
    for (const auto& [kind, name] : kinds)
    {
        folder.apply(planNewTarget(loaded.model, wanted(loaded.model, kind, name)));
    }
    ASSERT_EQ(run(configure), 0) << folder.read("log.txt");
    loaded = loadFileApi(build, "Debug");
    ASSERT_TRUE(loaded.ok()) << loaded.error;
    for (const auto& [kind, name] : kinds)
    {
        ASSERT_NE(loaded.model.find(name), nullptr) << name;
    }
    EXPECT_EQ(loaded.model.find("app_tests")->kind, ProductKind::Test);
    for (const char* item : {"fixed", "dyn", "ws2_32"})
    {
        folder.apply(planNewLink(loaded.model, "app", item));
    }
    folder.write("app/main.cpp", "#include <dyn.h>\n#include <fixed.h>\nint main() { return dyn_version() + fixed_version() == 2 ? 0 : 1; }\n");
    ASSERT_EQ(run(configure + " && cmake --build out"), 0) << folder.read("log.txt") << folder.read("app/CMakeLists.txt");
    EXPECT_EQ(run("out\\app\\app.exe"), 0) << "finds dyn.dll beside it";
    EXPECT_EQ(run("out\\app_tests\\app_tests.exe"), 0);
}
