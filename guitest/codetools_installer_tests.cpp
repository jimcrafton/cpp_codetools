// GUI tests of Build > Build Installer and Installer Settings (build/installer.h): a small CMake project in a temp folder
// becomes an MSI with the real winstaller.exe. The MSI is never installed.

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

class InstallerProject {
public:
    InstallerProject() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_gui_installer_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "release", "displayName": "Release", "generator": "Ninja", "binaryDir": "${sourceDir}/out", "cacheVariables": {"CMAKE_BUILD_TYPE": "Release"}}]}
)");
        write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\ninstall(TARGETS tiny RUNTIME DESTINATION bin)\n");
        write("main.cpp", "int main() { return 0; }\n");
    }
    ~InstallerProject() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path project() const { return root_ / "tiny"; }
    fs::path msi() const { return project() / "out" / "installer" / "tiny.msi"; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }
    std::string read(const std::string& name) const {
        std::ifstream in(project() / name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    std::vector<std::string> arguments() const { return argumentsFor(project()); }
    std::vector<std::string> argumentsFor(const fs::path& folder) const {
        return { folder.string(), "--session", (root_ / "session.json5").string(), "--settings", (root_ / "settings.json5").string(), "--no-mcp" };
    }

private:
    fs::path root_;
};

// winstaller.exe's folder first on PATH, which the IDE inherits.
class WinstallerOnPath {
public:
    WinstallerOnPath() {
        wchar_t* value = nullptr;
        std::size_t size = 0;
        _wdupenv_s(&value, &size, L"PATH");
        was_ = value != nullptr ? value : L"";
        std::free(value);
        std::error_code ec;
        for (const char* preset : { "ninja-release", "ninja-debug" }) {
            const fs::path folder = fs::u8path(WINSTALLER_TEST_ROOT) / "out" / "ninja" / preset;
            if (!found_ && fs::exists(folder / "winstaller.exe", ec)) {
                found_ = true;
                ::SetEnvironmentVariableW(L"PATH", (fs::path(folder).make_preferred().wstring() + L";" + was_).c_str());
            }
        }
    }
    ~WinstallerOnPath() { ::SetEnvironmentVariableW(L"PATH", was_.c_str()); }
    bool found() const { return found_; }

private:
    std::wstring was_;
    bool found_ = false;
};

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

bool gone(guitest::App& app, const std::string& view) {
    return waitFor(std::chrono::seconds(10), [&]() {
        try {
            app.find(view);
            return false;
        } catch (const std::exception&) {
            return true;
        }
    });
}

void retype(guitest::App& app, const std::string& field, const std::wstring& text) {
    app.click(field);
    app.key('A', true);
    app.type(text);
}

constexpr std::chrono::minutes kBuildTime{ 3 };   // the first build also captures the VS environment

} // namespace

TEST(CodetoolsInstallerGui, AProjectBecomesAnMsiAndAMistakeShowsInProblems) {
    WinstallerOnPath winstaller;
    if (!winstaller.found()) {
        GTEST_SKIP() << "no built winstaller.exe";
    }
    InstallerProject project;
    guitest::App app(CODETOOLS_EXE, project.arguments());

    // No installer.json5 yet: the settings are asked for, and Save goes on to build.
    app.chooseMenuItem("menuBar", "Build", "Build Installer");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerId").visible; }));
    EXPECT_FALSE(app.find("installerSave").enabled) << "no id";
    EXPECT_EQ(app.textOf("installerName"), "tiny");
    app.click("installerId");
    app.type(L"com.example.winstallertest");
    app.click("installerPublisher");
    app.type(L"Example");
    retype(app, "installerProgram", L"bin/tiny.exe");
    ASSERT_TRUE(app.find("installerSave").enabled) << app.property("installerHint", "text");
    app.click("installerSave");
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return app.property("buildStatus", "text").find("Build Installer succeeded") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(project.msi()));
    EXPECT_NE(app.textOf("buildOutput").find("Installer: "), std::string::npos) << app.textOf("buildOutput");
    EXPECT_NE(project.read("installer.json5").find("com.example.winstallertest"), std::string::npos);

    // A change: the id is locked, and a comment of the user's stays.
    std::string config = project.read("installer.json5");
    config.insert(config.find("  name:"), "  // my own words\n");
    project.write("installer.json5", config);
    ::Sleep(2000);   // the open tab reads the file again
    app.chooseMenuItem("menuBar", "Build", "Installer Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerVersion").visible; }));
    EXPECT_FALSE(app.find("installerId").enabled);
    retype(app, "installerVersion", L"1.x");
    EXPECT_FALSE(app.find("installerSave").enabled);
    retype(app, "installerVersion", L"1.2.0");
    app.click("installerSave");
    ASSERT_TRUE(gone(app, "installerVersion"));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return project.read("installer.json5").find("1.2.0") != std::string::npos; }));
    EXPECT_NE(project.read("installer.json5").find("// my own words"), std::string::npos) << project.read("installer.json5");
    ASSERT_TRUE(app.closeWindow());
}

TEST(CodetoolsInstallerGui, AWrongKeyIsAProblemThatOpensAtItsLine) {
    WinstallerOnPath winstaller;
    if (!winstaller.found()) {
        GTEST_SKIP() << "no built winstaller.exe";
    }
    InstallerProject project;
    project.write("installer.json5", "{\n  id: \"com.example.winstallertest\",\n  name: \"Tiny\", version: \"1.0.0\", publisher: \"Example\",\n  shortcut: [],\n}\n");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.chooseMenuItem("menuBar", "Build", "Build Installer");
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return app.property("buildStatus", "text").find("Build Installer failed") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("problemsTable").visible; }));
    app.clickTableRow("problemsTable", "installer.json5");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return static_cast<int>(app.caret("cppEditorText").number("line")) == 4; }));
    EXPECT_FALSE(fs::exists(project.msi()));
}

TEST(CodetoolsInstallerGui, TheBuildCanGiveTheVersion) {
    WinstallerOnPath winstaller;
    if (!winstaller.found()) {
        GTEST_SKIP() << "no built winstaller.exe";
    }
    InstallerProject project;
    project.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\ninstall(TARGETS tiny RUNTIME DESTINATION bin)\n"
                                    "install(CODE \"file(WRITE \\\"${CMAKE_BINARY_DIR}/installer/version.txt\\\" 3.4.567)\")\n");
    project.write("installer.json5", "{\n  id: \"com.example.winstallertest\",\n  name: \"Tiny\", version: \"1.0.0\", publisher: \"Example\",\n}\n");
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.chooseMenuItem("menuBar", "Build", "Installer Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerVersion").visible; }));
    retype(app, "installerVersion", L"build");
    ASSERT_TRUE(app.find("installerSave").enabled) << app.property("installerHint", "text");
    app.click("installerSave");
    ASSERT_TRUE(gone(app, "installerVersion"));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return project.read("installer.json5").find("version: \"build\"") != std::string::npos; })) << project.read("installer.json5");
    app.chooseMenuItem("menuBar", "Build", "Build Installer");
    ASSERT_TRUE(waitFor(kBuildTime, [&]() { return app.property("buildStatus", "text").find("Build Installer succeeded") != std::string::npos; }))
        << app.property("buildStatus", "text") << "\n" << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(project.msi()));
}

TEST(CodetoolsInstallerGui, TheSettingsFileCanBeAnywhereInTheProject) {
    InstallerProject project;
    guitest::App app(CODETOOLS_EXE, project.arguments());
    app.chooseMenuItem("menuBar", "Build", "Installer Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerId").visible; }));
    EXPECT_EQ(app.textOf("installerFile"), "installer.json5");
    app.click("installerId");
    app.type(L"com.example.winstallertest");
    app.click("installerPublisher");
    app.type(L"Example");
    retype(app, "installerFile", L"../setup.json5");
    EXPECT_FALSE(app.find("installerSave").enabled) << "outside the project";
    retype(app, "installerFile", L"ship/setup.json5");
    ASSERT_TRUE(app.find("installerSave").enabled) << app.property("installerHint", "text");
    app.click("installerSave");
    ASSERT_TRUE(gone(app, "installerVersion"));
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return project.read("ship/setup.json5").find("com.example.winstallertest") != std::string::npos; }));
    EXPECT_NE(project.read(".codetools/project.json5").find("ship/setup.json5"), std::string::npos) << project.read(".codetools/project.json5");
    EXPECT_EQ(project.read("installer.json5"), "");

    // Another file that is there already: its settings are shown, not overwritten.
    const std::string other = "{\n  id: \"com.example.other\",\n  name: \"Other\", version: \"2.0.0\", publisher: \"Example\",\n}\n";
    project.write("other.json5", other);
    app.chooseMenuItem("menuBar", "Build", "Installer Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerVersion").visible; }));
    EXPECT_EQ(app.textOf("installerFile"), "ship/setup.json5");
    retype(app, "installerFile", L"other.json5");
    app.click("installerSave");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        try {
            return app.textOf("installerId") == "com.example.other";
        } catch (const std::exception&) {
            return false;   // between the two dialogs
        }
    }));
    app.click("installerCancel");
    ASSERT_TRUE(gone(app, "installerVersion"));
    EXPECT_EQ(project.read("other.json5"), other);
}

// codetools' own installer, from its own IDE. It builds the preset "Installer" (minutes the first time) and raises the build number in
// VERSION.state, so it runs only when asked for: --gtest_also_run_disabled_tests.
TEST(CodetoolsInstallerGui, DISABLED_CodetoolsPacksItself) {
    const fs::path repo = fs::u8path(CPPTOOLS_SOURCE_DIR);
    const fs::path msi = repo / "out" / "ninja" / "installer" / "installer" / (repo.filename().string() + ".msi");
    std::error_code ignored;
    fs::remove(msi, ignored);
    InstallerProject other;   // for its session and settings files
    guitest::App app(CODETOOLS_EXE, other.argumentsFor(repo));
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.find("buildPreset").enabled; }));
    app.chooseMenuItem("menuBar", "Build", "Installer Settings...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("installerVersion").visible; }));
    EXPECT_EQ(app.textOf("installerFile"), "deploy/installer.json5");
    EXPECT_EQ(app.textOf("installerId"), "com.jimcrafton.codetools");
    EXPECT_FALSE(app.find("installerId").enabled);
    EXPECT_EQ(app.textOf("installerProgram"), "codetools.exe");
    app.click("installerSave");   // nothing changed
    ASSERT_TRUE(gone(app, "installerVersion"));

    app.click("buildPreset");
    app.key(VK_ESCAPE);   // the list closed, the control focused: Down steps through the presets
    for (int i = 0; i < 10 && app.textOf("buildPreset") != "Installer"; ++i) {
        app.key(VK_DOWN);
    }
    ASSERT_EQ(app.textOf("buildPreset"), "Installer");
    app.chooseMenuItem("menuBar", "Build", "Build Installer");
    ASSERT_TRUE(waitFor(std::chrono::minutes(40), [&]() {
        const std::string status = app.property("buildStatus", "text");
        return status.find("Build Installer succeeded") != std::string::npos || status.find("Build Installer failed") != std::string::npos;
    })) << app.property("buildStatus", "text");
    EXPECT_NE(app.property("buildStatus", "text").find("succeeded"), std::string::npos) << app.textOf("buildOutput");
    EXPECT_TRUE(fs::exists(msi));
}
