// What F5 and Ctrl+F5 start (ide/RunTarget.h).
#include <RunTarget.h>

#include <paths/paths.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

std::vector<std::wstring>& touched() {
    static std::vector<std::wstring> paths;
    return paths;
}

struct Project {
    fs::path folder = fs::temp_directory_path() / ("run_target_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    Project() {
        fs::create_directories(folder / "out");
        fs::create_directories(folder / "data");
        std::ofstream(folder / "out" / "app.exe") << "x";
    }
    ~Project() {
        std::error_code ec;
        fs::remove_all(folder, ec);
    }
    build::TargetInfo app() const { return {"app", "executable", "application", (folder / "out" / "app.exe").generic_u8string()}; }
};

const build::TargetInfo kApp{"app", "executable", "application", "C:/o/app.exe"};
const build::TargetInfo kOther{"other", "executable", "application", "C:/o/other.exe"};
const build::TargetInfo kTests{"app_tests", "executable", "test", "C:/o/app_tests.exe"};
const build::TargetInfo kLib{"core", "static library", "library", "C:/o/core.lib"};

} // namespace

TEST(RunTarget, TheSelectedProgramOrTheOnlyOne) {
    std::string error;
    EXPECT_EQ(pickRunTarget({kApp, kOther, kTests, kLib}, "app_tests", error)->name, "app_tests");
    EXPECT_EQ(pickRunTarget({kApp, kTests, kLib}, "", error)->name, "app") << "the only application";
    EXPECT_EQ(pickRunTarget({kApp, kTests}, "all", error)->name, "app");
    EXPECT_EQ(pickRunTarget({kTests, kLib}, "", error)->name, "app_tests") << "the only program";
    EXPECT_EQ(error, "");
}

TEST(RunTarget, SaysWhyThereIsNone) {
    std::string error;
    EXPECT_FALSE(pickRunTarget({kApp, kOther}, "", error));
    EXPECT_NE(error.find("several"), std::string::npos) << error;
    EXPECT_FALSE(pickRunTarget({kLib}, "", error));
    EXPECT_NE(error.find("no program"), std::string::npos) << error;
    EXPECT_FALSE(pickRunTarget({kApp, kLib}, "core", error));
    EXPECT_NE(error.find("core is not a program"), std::string::npos) << error;
    EXPECT_FALSE(pickRunTarget({kApp}, "gone", error));
    EXPECT_NE(error.find("gone"), std::string::npos) << error;
}

TEST(RunTarget, ThePlanUsesTheSettings) {
    Project project;
    std::string error;
    auto plan = makeLaunchPlan(project.app(), LaunchSettings(), project.folder, error);
    ASSERT_TRUE(plan) << error;
    EXPECT_EQ(plan->cwd, project.folder / "out") << "the program's own folder";
    EXPECT_FALSE(plan->env) << "the IDE's";

    LaunchSettings settings;
    settings.args = "--x \"a b\"";
    settings.cwd = "data";
    settings.env = {"RUN_TARGET_TEST=1"};
    plan = makeLaunchPlan(project.app(), settings, project.folder, error);
    ASSERT_TRUE(plan) << error;
    EXPECT_EQ(plan->args, settings.args);
    EXPECT_EQ(plan->cwd, project.folder / "data");
    ASSERT_TRUE(plan->env);
    EXPECT_EQ(plan->env->at("run_target_test"), "1");
    EXPECT_EQ(plan->env->count("PATH"), 1u);
}

TEST(RunTarget, WhatCannotStartIsRefusedWithTheReason) {
    Project project;
    std::string error;
    build::TargetInfo gone = project.app();
    gone.artifact += "x";
    EXPECT_FALSE(makeLaunchPlan(gone, LaunchSettings(), project.folder, error));
    EXPECT_NE(error.find("does not exist"), std::string::npos) << error;

    LaunchSettings settings;
    settings.cwd = "nowhere";
    EXPECT_FALSE(makeLaunchPlan(project.app(), settings, project.folder, error));
    EXPECT_NE(error.find("No such folder"), std::string::npos) << error;
    settings.cwd.clear();
    settings.env = {"NOVALUE"};
    EXPECT_FALSE(makeLaunchPlan(project.app(), settings, project.folder, error));
    EXPECT_NE(error.find("NAME=value"), std::string::npos) << error;
}

// A cloned repository's .codetools\ must not make the IDE log on to someone's server.
TEST(RunTarget, AShareInTheSettingsIsRefusedWithoutTouchingIt) {
    Project project;
    touched().clear();
    const paths::TouchObserver before = paths::setTouchObserver([](const std::wstring& path) { touched().push_back(path); });
    std::string error;
    LaunchSettings settings;
    settings.cwd = "\\\\run-target-test.invalid\\share";
    EXPECT_FALSE(makeLaunchPlan(project.app(), settings, project.folder, error));
    EXPECT_NE(error.find("not on this computer"), std::string::npos) << error;
    build::TargetInfo remote = project.app();
    remote.artifact = "//run-target-test.invalid/share/app.exe";
    EXPECT_FALSE(makeLaunchPlan(remote, LaunchSettings(), project.folder, error));
    EXPECT_NE(error.find("not on this computer"), std::string::npos) << error;
    paths::setTouchObserver(before);
    for (const std::wstring& path : touched()) {
        EXPECT_EQ(path.find(L"invalid"), std::wstring::npos);
    }
}

TEST(RunTarget, EnvironmentEntriesExpandReplaceAndRemove) {
    const build::Environment base{{"PATH", "C:\\bin"}, {"KEEP", "k"}, {"GONE", "g"}};
    const build::Environment env = withOverrides(base, {"path=D:\\dll;%Path%", "GONE=", "NEW=100%", "ODD=%nope%%KEEP%", "=bad", "bad"});
    EXPECT_EQ(env, (build::Environment{{"PATH", "D:\\dll;C:\\bin"}, {"KEEP", "k"}, {"NEW", "100%"}, {"ODD", "%nope%k"}}));
}
