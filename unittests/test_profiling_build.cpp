// Which builds are worth profiling, and the preset that is added for one (ide/profile/ProfilingBuild).
#include <profile/ProfilingBuild.h>

#include <build/cmakebackend.h>
#include <build/process.h>

#include <gtest/gtest.h>

#include "tempfolder.h"

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace codetools;

namespace {

std::string read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// cmake reads the preset files itself, and more strictly than we do. The one that configured this build: none needs to be on the PATH.
std::string listedByCMake(const std::filesystem::path& folder) {
    build::ProcessOptions list;
    list.args = {CMAKE_TEST_EXE, "--list-presets=all"};
    list.cwd = folder;
    std::vector<std::string> lines;
    std::string all;
    EXPECT_EQ(build::runAndCapture(list, lines, all), 0);
    for (const std::string& line : lines) {
        all += line + "\n";
    }
    return all;
}

const char* const kPresets = R"({"version": 3, "configurePresets": [
  {"name": "base", "hidden": true, "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}"},
  {"name": "debug", "displayName": "Debug", "inherits": "base", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug", "MINE": "ON"}},
  {"name": "release", "inherits": "base", "cacheVariables": {"CMAKE_BUILD_TYPE": "Release", "CMAKE_CXX_FLAGS_RELEASE": "/O2 /GL"}},
  {"name": "gnu", "inherits": "debug", "cacheVariables": {"CMAKE_CXX_COMPILER": "C:/mingw/bin/g++.exe"}},
  {"name": "vs", "generator": "Visual Studio 18 2026", "binaryDir": "${sourceDir}/build"}],
 "buildPresets": [{"name": "vs-debug", "displayName": "VS Debug", "configurePreset": "vs", "configuration": "Debug", "targets": ["app"]}]})";

} // namespace

TEST(ProfilingBuild, SaysWhichBuildsMislead) {
    EXPECT_FALSE(optimizedConfiguration("Debug"));
    EXPECT_FALSE(optimizedConfiguration(""));
    EXPECT_TRUE(optimizedConfiguration("Release"));
    EXPECT_TRUE(optimizedFlags({"-O0", "-g", "-O2"}));
    EXPECT_FALSE(optimizedFlags({"-O2", "-O0"}));
    EXPECT_TRUE(optimizedFlags({"-g"}));
    EXPECT_EQ(profileNote(true, true), "");
    EXPECT_NE(profileNote(false, false).find("optimized"), std::string::npos);
    EXPECT_NE(profileNote(false, false).find("no PDB"), std::string::npos);
}

TEST(ProfilingBuild, FindsThePdbAProgramNames) {
    const TempFolder folder("profiling_pdb");
    EXPECT_TRUE(hasPdb(PROFILE_LOAD_EXE));
    std::filesystem::copy_file(PROFILE_LOAD_EXE, folder.path() / "other.exe");
    EXPECT_TRUE(hasPdb(folder.path() / "other.exe")) << "where it was linked";
    wchar_t windows[MAX_PATH] = {};
    ::GetWindowsDirectoryW(windows, MAX_PATH);
    EXPECT_FALSE(hasPdb(std::filesystem::path(windows) / "System32" / "notepad.exe")) << "names one that isn't here";
    folder.write("text.exe", "not a program");
    EXPECT_FALSE(hasPdb(folder.path() / "text.exe"));
    EXPECT_FALSE(hasPdb(folder.path() / "none.exe"));
}

TEST(ProfilingBuild, AddsAPresetThatInheritsTheSelectedOne) {
    const TempFolder folder("profiling_preset");
    folder.write("CMakePresets.json", kPresets);
    EXPECT_FALSE(findProfilingPreset(build::loadPresets(folder.path()), "debug")) << "release has no symbols";
    std::string error;
    const auto made = addProfilingPreset(build::loadPresets(folder.path()), "debug", error);
    ASSERT_TRUE(made) << error;
    EXPECT_EQ(made->id, "debug-profile");
    EXPECT_EQ(made->displayName, "Debug (profile)");
    build::Presets now = build::loadPresets(folder.path());
    EXPECT_TRUE(now.errors.empty());
    const build::ConfigurePreset* preset = now.findConfigure("debug-profile");
    ASSERT_NE(preset, nullptr);
    EXPECT_TRUE(preset->user);
    EXPECT_EQ(preset->generator, "Ninja");
    EXPECT_EQ(preset->binaryDir, folder.path() / "out" / "debug-profile");
    EXPECT_EQ(preset->cacheVariables.at("MINE"), "ON");
    EXPECT_EQ(preset->cacheVariables.at("CMAKE_CXX_FLAGS_RELEASE"), "/O2 /Ob2 /DNDEBUG /Zi");
    EXPECT_NE(preset->cacheVariables.at("CMAKE_EXE_LINKER_FLAGS_RELEASE").find("/DEBUG"), std::string::npos);
    EXPECT_EQ(build::configurationOf(now, "debug-profile"), "Release");
    const auto found = findProfilingPreset(now, "debug");
    ASSERT_TRUE(found);
    EXPECT_EQ(found->id, "debug-profile") << "next time it is used, not added again";

    // More beside it: the inherited flags stay, a compiler with other flags, and a generator with several configurations.
    ASSERT_TRUE(addProfilingPreset(now, "release", error)) << error;
    ASSERT_TRUE(addProfilingPreset(build::loadPresets(folder.path()), "gnu", error)) << error;
    ASSERT_TRUE(addProfilingPreset(build::loadPresets(folder.path()), "vs-debug", error)) << error;
    now = build::loadPresets(folder.path());
    EXPECT_TRUE(now.errors.empty());
    ASSERT_NE(now.findConfigure("debug-profile"), nullptr);
    EXPECT_EQ(now.findConfigure("release-profile")->cacheVariables.at("CMAKE_CXX_FLAGS_RELEASE"), "/O2 /GL /Zi");
    EXPECT_EQ(now.findConfigure("gnu-profile")->cacheVariables.at("CMAKE_BUILD_TYPE"), "RelWithDebInfo");
    EXPECT_EQ(now.findConfigure("gnu-profile")->cacheVariables.count("CMAKE_CXX_FLAGS_RELEASE"), 0u);
    EXPECT_EQ(now.findConfigure("vs-profile")->binaryDir, folder.path() / "build" / "vs-profile");
    EXPECT_EQ(now.findConfigure("vs-profile")->cacheVariables.count("CMAKE_BUILD_TYPE"), 0u);
    ASSERT_NE(now.findBuild("vs-profile"), nullptr);
    EXPECT_EQ(now.findBuild("vs-profile")->configuration, "Release");
    EXPECT_EQ(now.findBuild("vs-profile")->targets, std::vector<std::string>{"app"}) << "the build preset is inherited too";
    EXPECT_EQ(findProfilingPreset(now, "vs-debug")->id, "vs-profile");
    const std::string all = listedByCMake(folder.path());
    EXPECT_NE(all.find("\"debug-profile\""), std::string::npos) << all;
    EXPECT_NE(all.find("\"vs-profile\""), std::string::npos) << all;
}

TEST(ProfilingBuild, LeavesTheUsersFileAsItIsWritten) {
    const TempFolder folder("profiling_user");
    folder.write("CMakePresets.json", kPresets);
    const std::string mine = "{\r\n  \"version\": 3,\r\n  \"configurePresets\": [\r\n    { \"name\": \"own\",   \"inherits\": \"debug\" }\r\n  ],\r\n"
                             "  \"vendor\": { \"x\": 1 }\r\n}\r\n";
    folder.write("CMakeUserPresets.json", mine);
    std::string error;
    ASSERT_TRUE(addProfilingPreset(build::loadPresets(folder.path()), "own", error)) << error;
    const std::string text = read(folder.path() / "CMakeUserPresets.json");
    EXPECT_NE(text.find("    { \"name\": \"own\",   \"inherits\": \"debug\" }"), std::string::npos) << text;
    EXPECT_NE(text.find("\"vendor\": { \"x\": 1 }"), std::string::npos) << text;
    EXPECT_NE(build::loadPresets(folder.path()).findConfigure("own-profile"), nullptr) << text;
    EXPECT_NE(listedByCMake(folder.path()).find("\"own-profile\""), std::string::npos) << text;
    std::printf("%s\n", text.c_str());

    // Neither list is there yet, or an empty one.
    for (const char* bare : {"{ \"version\": 3 }", "{\n  \"version\": 3,\n  \"configurePresets\": []\n}\n"}) {
        folder.write("CMakeUserPresets.json", bare);
        ASSERT_TRUE(addProfilingPreset(build::loadPresets(folder.path()), "debug", error)) << error;
        EXPECT_NE(listedByCMake(folder.path()).find("\"debug-profile\""), std::string::npos) << read(folder.path() / "CMakeUserPresets.json");
    }

    // Errors in it: said, and nothing is changed.
    const std::string broken = "{ \"version\": 3, \"configurePresets\": [ ";
    folder.write("CMakeUserPresets.json", broken);
    EXPECT_FALSE(addProfilingPreset(build::loadPresets(folder.path()), "debug", error));
    EXPECT_NE(error, "");
    EXPECT_EQ(read(folder.path() / "CMakeUserPresets.json"), broken);
}

TEST(ProfilingBuild, AFolderWithoutPresetsUsesTheBuiltInRelease) {
    const TempFolder folder("profiling_builtin");
    folder.write("CMakeLists.txt", "project(a)\n");
    const build::Presets presets = build::loadPresets(folder.path());
    ASSERT_TRUE(findProfilingPreset(presets, "default-debug"));
    EXPECT_EQ(findProfilingPreset(presets, "default-debug")->id, "default-release");
    EXPECT_FALSE(canAddProfilingPreset(presets, "default-debug")) << "a file would hide the built-in ones";
    std::string error;
    EXPECT_FALSE(addProfilingPreset(presets, "default-debug", error));
    EXPECT_FALSE(std::filesystem::exists(folder.path() / "CMakeUserPresets.json"));
}
