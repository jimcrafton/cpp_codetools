#include <build/devenv.h>
#include <build/diagnostics.h>
#include <build/directories.h>
#include <build/fileusers.h>
#include <build/presets.h>
#include <build/process.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <random>
#include <thread>

namespace fs = std::filesystem;
using namespace build;

namespace {

class TempDir {
public:
    TempDir() {
        std::random_device rd;
        path_ = fs::temp_directory_path() / ("cppbuild_test_" + std::to_string(rd()));
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    const fs::path& path() const { return path_; }
    void write(const std::string& name, const std::string& text) const {
        fs::create_directories((path_ / name).parent_path());
        std::ofstream(path_ / name, std::ios::binary) << text;
    }

private:
    fs::path path_;
};

std::vector<Diagnostic> parseAll(DiagnosticParser& parser, const std::vector<std::string>& lines) {
    std::vector<Diagnostic> out;
    for (const std::string& l : lines) {
        for (Diagnostic& d : parser.feed(l)) {
            out.push_back(std::move(d));
        }
    }
    for (Diagnostic& d : parser.finish()) {
        out.push_back(std::move(d));
    }
    return out;
}

const fs::path kSource = "D:\\proj";
const fs::path kBuild = "D:\\proj\\out\\build\\dbg";

} // namespace

// ---- presets ----

TEST(BuildPresets, InheritedFieldsAndMacrosResolve) {
    TempDir dir;
    dir.write("CMakePresets.json", R"({
      "version": 3,
      "configurePresets": [
        {"name": "base", "hidden": true, "generator": "Ninja", "binaryDir": "${sourceDir}/out/build/${presetName}",
         "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug", "FOO": {"type": "BOOL", "value": "ON"}}},
        {"name": "dbg", "displayName": "Debug", "inherits": "base"},
        {"name": "rel", "inherits": ["base"], "cacheVariables": {"CMAKE_BUILD_TYPE": "Release"}}
      ],
      "buildPresets": [ {"name": "dbg-build", "configurePreset": "dbg", "targets": ["app"]} ]
    })");
    const Presets p = loadPresets(dir.path());
    EXPECT_TRUE(p.errors.empty());
    ASSERT_EQ(p.configure.size(), 3u);
    const ConfigurePreset* dbg = p.findConfigure("dbg");
    ASSERT_NE(dbg, nullptr);
    EXPECT_EQ(dbg->generator, "Ninja");
    EXPECT_EQ(dbg->displayName, "Debug");
    EXPECT_FALSE(dbg->hidden);
    EXPECT_EQ(dbg->binaryDir, (dir.path() / "out" / "build" / "dbg").lexically_normal());
    EXPECT_TRUE(dbg->needsDevEnvironment());
    const ConfigurePreset* rel = p.findConfigure("rel");
    EXPECT_EQ(rel->cacheVariables.at("CMAKE_BUILD_TYPE"), "Release");
    EXPECT_EQ(rel->cacheVariables.at("FOO"), "ON");
    EXPECT_EQ(rel->displayName, "rel");
    EXPECT_TRUE(p.findConfigure("base")->hidden);

    const std::vector<BuildChoice> choices = p.choices();
    ASSERT_EQ(choices.size(), 2u);   // the build preset, then "rel" (no build preset); "base" is hidden
    EXPECT_EQ(choices[0].id, "dbg-build");
    EXPECT_EQ(choices[0].configurePreset, "dbg");
    EXPECT_EQ(choices[0].buildPreset, "dbg-build");
    EXPECT_EQ(choices[1].id, "rel");
    EXPECT_EQ(choices[1].buildPreset, "");
    EXPECT_EQ(p.findBuild("dbg-build")->targets, std::vector<std::string>{"app"});
}

TEST(BuildPresets, UserPresetsAndIncludesAreRead) {
    TempDir dir;
    dir.write("CMakePresets.json", R"({"version": 4, "include": ["more/extra.json"],
      "configurePresets": [{"name": "a", "inherits": "x", "binaryDir": "build/a"}]})");
    dir.write("more/extra.json", R"({"version": 4, "configurePresets": [{"name": "x", "hidden": true, "generator": "Visual Studio 18 2026"}]})");
    dir.write("CMakeUserPresets.json", R"({"version": 4, "configurePresets": [{"name": "mine", "inherits": "a", "binaryDir": "${fileDir}/mine"}]})");
    const Presets p = loadPresets(dir.path());
    EXPECT_TRUE(p.errors.empty()) << p.errors.front();
    const ConfigurePreset* a = p.findConfigure("a");
    ASSERT_NE(a, nullptr);
    EXPECT_EQ(a->generator, "Visual Studio 18 2026");
    EXPECT_FALSE(a->needsDevEnvironment());
    EXPECT_EQ(a->binaryDir, (dir.path() / "build" / "a").lexically_normal());
    const ConfigurePreset* mine = p.findConfigure("mine");
    ASSERT_NE(mine, nullptr);
    EXPECT_TRUE(mine->user);
    EXPECT_EQ(mine->binaryDir, (dir.path() / "mine").lexically_normal());
}

TEST(BuildPresets, ConditionsHidePresetsForOtherHosts) {
    TempDir dir;
    dir.write("CMakePresets.json", R"({"version": 3, "configurePresets": [
      {"name": "win", "generator": "Ninja", "condition": {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows"}},
      {"name": "linux", "generator": "Ninja", "condition": {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Linux"}},
      {"name": "any", "generator": "Ninja", "condition": {"type": "anyOf", "conditions": [
         {"type": "const", "value": false}, {"type": "inList", "string": "${hostSystemName}", "list": ["Darwin", "Windows"]}]}},
      {"name": "not", "generator": "Ninja", "condition": {"type": "not", "condition": {"type": "matches", "string": "Windows", "regex": "^Win"}}}
    ]})");
    const Presets p = loadPresets(dir.path());
    EXPECT_TRUE(p.findConfigure("win")->enabled);
    EXPECT_FALSE(p.findConfigure("linux")->enabled);
    EXPECT_TRUE(p.findConfigure("any")->enabled);
    EXPECT_FALSE(p.findConfigure("not")->enabled);
    std::vector<std::string> ids;
    for (const BuildChoice& c : p.choices()) {
        ids.push_back(c.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string>{"win", "any"}));
}

TEST(BuildPresets, AFolderWithoutPresetsHasNoChoicesAndNoErrors) {
    TempDir dir;
    const Presets p = loadPresets(dir.path());
    EXPECT_TRUE(p.errors.empty());
    EXPECT_TRUE(p.choices().empty());
}

TEST(BuildPresets, AFolderWithOnlyACMakeListsGetsTheBuiltInDefaults) {
    TempDir dir;
    dir.write("CMakeLists.txt", "project(x)\n");
    const Presets p = loadPresets(dir.path());
    ASSERT_EQ(p.configure.size(), 2u);
    EXPECT_TRUE(p.configure[0].builtIn);
    EXPECT_EQ(p.configure[0].name, "default-debug");
    EXPECT_EQ(p.configure[0].generator, "Ninja");
    EXPECT_EQ(p.configure[0].binaryDir, (dir.path() / "out" / "build" / "default-debug").lexically_normal());
    EXPECT_EQ(p.configure[0].cacheVariables.at("CMAKE_BUILD_TYPE"), "Debug");
    EXPECT_EQ(p.configure[1].name, "default-release");
    const std::vector<BuildChoice> choices = p.choices();
    ASSERT_EQ(choices.size(), 2u);
    EXPECT_EQ(choices[0].id, "default-debug");
    EXPECT_EQ(choices[0].buildPreset, "");

    // A preset file, even one offering nothing visible, means no defaults.
    dir.write("CMakePresets.json", R"({"version": 3, "configurePresets": [{"name": "h", "hidden": true}]})");
    EXPECT_TRUE(loadPresets(dir.path()).choices().empty());
}

TEST(BuildPresets, BrokenJsonIsReported) {
    TempDir dir;
    dir.write("CMakePresets.json", "{ \"version\": 3, \"configurePresets\": [ { \"name\": ");
    const Presets p = loadPresets(dir.path());
    EXPECT_FALSE(p.errors.empty());
}

TEST(BuildPresets, MacroExpansion) {
    _putenv_s("CPPBUILD_TEST_VAR", "hello");
    EXPECT_EQ(expandMacros("$env{CPPBUILD_TEST_VAR}/${presetName}/${dollar}/${unknown}", "C:\\src", "p", "Ninja", "C:\\src"),
              "hello/p/$/${unknown}");
    EXPECT_EQ(expandMacros("${sourceDir}/x ${sourceDirName} ${generator}", "C:\\a\\src", "p", "Ninja", ""), "C:/a/src/x src Ninja");
    EXPECT_EQ(expandMacros("cost $5", "C:\\src", "", "", ""), "cost $5");
}

// ---- diagnostics ----

TEST(BuildDiagnostics, MsvcErrorsWarningsAndNotes) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        R"(D:\proj\src\main.cpp(12): error C2065: 'x': undeclared identifier)",
        R"(D:\proj\src\main.cpp(14,9): warning C4100: 'y': unreferenced parameter)",
        R"(D:\proj\src\a.h(3): note: see declaration of 'f')",
        R"(D:\proj\src\b.cpp(7): fatal error C1083: Cannot open include file: 'nope.h': No such file or directory)",
    });
    ASSERT_EQ(d.size(), 4u);
    EXPECT_EQ(d[0].severity, Severity::Error);
    EXPECT_EQ(d[0].file, fs::path(R"(D:\proj\src\main.cpp)"));
    EXPECT_EQ(d[0].line, 12u);
    EXPECT_EQ(d[0].column, 0u);
    EXPECT_EQ(d[0].code, "C2065");
    EXPECT_EQ(d[0].message, "'x': undeclared identifier");
    EXPECT_EQ(d[1].severity, Severity::Warning);
    EXPECT_EQ(d[1].column, 9u);
    EXPECT_EQ(d[2].severity, Severity::Note);
    EXPECT_EQ(d[2].code, "");
    EXPECT_EQ(d[3].severity, Severity::Error);
    EXPECT_EQ(d[3].code, "C1083");
}

TEST(BuildDiagnostics, MsBuildPrefixesAndProjectSuffixesAreStrippedAndRepeatsDropped) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        R"(  3>D:\proj\src\main.cpp(12,5): error C2065: 'x': undeclared identifier [D:\proj\build\app.vcxproj])",
        R"(    D:\proj\src\main.cpp(12,5): error C2065: 'x': undeclared identifier [D:\proj\build\app.vcxproj])",
    });
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0].message, "'x': undeclared identifier");
    EXPECT_EQ(d[0].column, 5u);
}

TEST(BuildDiagnostics, ClangStyleWithRelativePathsResolvesAgainstTheBuildFolder) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        "../../../src/main.cpp:3:10: error: use of undeclared identifier 'x'",
        R"(D:\proj\src\a.cpp:5:1: warning: unused variable 'y' [-Wunused-variable])",
        "[2/3] Building CXX object CMakeFiles/app.dir/src/main.cpp.obj",
        "FAILED: CMakeFiles/app.dir/src/main.cpp.obj",
    });
    ASSERT_EQ(d.size(), 2u);
    EXPECT_EQ(d[0].file, fs::path(R"(D:\proj\src\main.cpp)"));
    EXPECT_EQ(d[0].line, 3u);
    EXPECT_EQ(d[0].column, 10u);
    EXPECT_EQ(d[1].file, fs::path(R"(D:\proj\src\a.cpp)"));
    EXPECT_EQ(d[1].message, "unused variable 'y' [-Wunused-variable]");
}

TEST(BuildDiagnostics, LinkerErrorsHaveNoFile) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        R"x(main.cpp.obj : error LNK2019: unresolved external symbol "void __cdecl f(void)" (?f@@YAXXZ) referenced in function main)x",
        "app.exe : fatal error LNK1120: 1 unresolved externals",
        "LINK : fatal error LNK1104: cannot open file 'app.exe'",
    });
    ASSERT_EQ(d.size(), 3u);
    EXPECT_TRUE(d[0].file.empty());
    EXPECT_EQ(d[0].code, "LNK2019");
    EXPECT_EQ(d[0].tool, "linker");
    EXPECT_EQ(d[0].message.rfind("main.cpp.obj: unresolved external symbol", 0), 0u);
    EXPECT_EQ(d[2].message, "cannot open file 'app.exe'");
}

TEST(BuildDiagnostics, CMakeMessagesCollectTheirIndentedLines) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        "-- Configuring incomplete, errors occurred!",
        "CMake Error at CMakeLists.txt:5 (add_executable):",
        "  Cannot find source file:",
        "",
        "    nope.cpp",
        "",
        "",
        "CMake Warning (dev) at sub/CMakeLists.txt:2 (project):",
        "  Policy CMP0000 is not set.",
        "This warning is for project developers.",
        "CMake Error: The source directory \"D:/x\" does not exist.",
    });
    ASSERT_EQ(d.size(), 3u);
    EXPECT_EQ(d[0].severity, Severity::Error);
    EXPECT_EQ(d[0].file, fs::path(R"(D:\proj\CMakeLists.txt)"));
    EXPECT_EQ(d[0].line, 5u);
    EXPECT_EQ(d[0].message, "Cannot find source file: nope.cpp");
    EXPECT_EQ(d[0].tool, "cmake");
    EXPECT_EQ(d[0].code, "");   // the CMake command is not a diagnostic code
    EXPECT_EQ(d[1].severity, Severity::Warning);
    EXPECT_EQ(d[1].file, fs::path(R"(D:\proj\sub\CMakeLists.txt)"));
    EXPECT_EQ(d[1].message, "Policy CMP0000 is not set.");
    EXPECT_TRUE(d[2].file.empty());
    EXPECT_EQ(d[2].message, "The source directory \"D:/x\" does not exist.");
}

TEST(BuildDiagnostics, NinjaErrors) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {"ninja: error: loading 'build.ninja': The system cannot find the file specified.",
                                     "ninja: build stopped: subcommand failed."});
    ASSERT_EQ(d.size(), 1u);
    EXPECT_EQ(d[0].tool, "ninja");
    EXPECT_EQ(d[0].message, "loading 'build.ninja': The system cannot find the file specified.");
}

TEST(BuildDiagnostics, OrdinaryLinesAreNotProblems) {
    DiagnosticParser parser(kSource, kBuild);
    const auto d = parseAll(parser, {
        "-- The CXX compiler identification is MSVC 19.50",
        "[1/2] Building CXX object CMakeFiles/error_reporting.dir/main.cpp.obj",
        "main.cpp",
        "Note: including file: D:\\x\\a.h",
        "  error_handling.vcxproj -> D:\\x\\Debug\\error_handling.exe",
    });
    EXPECT_TRUE(d.empty());
}

// ---- process ----

TEST(BuildProcess, QuotingFollowsCommandLineToArgvRules) {
    EXPECT_EQ(quoteArgument("plain"), "plain");
    EXPECT_EQ(quoteArgument(""), "\"\"");
    EXPECT_EQ(quoteArgument("a b"), "\"a b\"");
    EXPECT_EQ(quoteArgument(R"(C:\a b\)"), R"("C:\a b\\")");
    EXPECT_EQ(quoteArgument(R"(say "hi")"), R"("say \"hi\"")");
    EXPECT_EQ(commandLine({"cmake", "--build", "C:\\x y"}), "cmake --build \"C:\\x y\"");
}

TEST(BuildProcess, LinesAndTheExitCodeArrive) {
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"echo one& echo two 1>&2& exit /b 3\"";
    std::vector<std::string> lines;
    std::string error;
    const int code = runAndCapture(options, lines, error);
    EXPECT_EQ(code, 3) << error;
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "one");
    EXPECT_EQ(lines[1], "two ");
}

TEST(BuildProcess, TheEnvironmentAndWorkingFolderAreTheOnesGiven) {
    TempDir dir;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"echo %CPPBUILD_X%& cd\"";
    options.cwd = dir.path();
    Environment env = currentEnvironment();
    env["CPPBUILD_X"] = "from-env";
    options.env = env;
    std::vector<std::string> lines;
    std::string error;
    ASSERT_EQ(runAndCapture(options, lines, error), 0) << error;
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "from-env");
    EXPECT_EQ(fs::path(lines[1]), dir.path());
}

TEST(BuildProcess, AMissingProgramIsAnError) {
    ProcessOptions options;
    options.args = {"C:\\definitely\\not\\here.exe"};
    std::vector<std::string> lines;
    std::string error;
    EXPECT_EQ(runAndCapture(options, lines, error), -1);
    EXPECT_FALSE(error.empty());
}

TEST(BuildProcess, KillEndsTheWholeTree) {
    // cmd starts a child (ping) that would run 30 s; killing must end both, and fast.
    Process process;
    std::atomic<int> exitCode{0};
    std::atomic<bool> exited{false};
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"";
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, [&](int code) { exitCode = code; exited = true; }, error)) << error;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_TRUE(process.running());
    const auto t0 = std::chrono::steady_clock::now();
    process.kill();
    process.wait();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
    EXPECT_TRUE(exited);
    EXPECT_EQ(exitCode, Process::kKilledExitCode);
    EXPECT_FALSE(process.running());
}

namespace {

// Waits until `process` runs the program `name`, and returns what usage() said then (empty after 10 s).
std::optional<ProcessUsage> usageWith(const Process& process, const std::string& name) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < end) {
        const std::optional<ProcessUsage> usage = process.usage();
        if (usage) {
            for (const ProcessUsage::Entry& entry : usage->processes) {
                if (!NoCaseLess()(entry.name, name) && !NoCaseLess()(name, entry.name)) {
                    return usage;
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

} // namespace

TEST(BuildProcess, UsageCoversTheTreeWhileItRuns) {
    Process process;
    EXPECT_FALSE(process.usage().has_value());
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"";
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
    const std::optional<ProcessUsage> usage = usageWith(process, "ping.exe");
    ASSERT_TRUE(usage.has_value());
    EXPECT_GE(usage->processes.size(), 2u);   // cmd too
    EXPECT_NE(process.pid(), 0u);
    EXPECT_TRUE(process.contains(process.pid()));
    std::uint64_t privateBytes = 0;
    std::uint64_t workingSet = 0;
    for (const ProcessUsage::Entry& entry : usage->processes) {
        EXPECT_TRUE(process.contains(entry.pid)) << entry.name;
        EXPECT_NE(entry.creationTime, 0u);
        EXPECT_GT(entry.privateBytes, 0u) << entry.name;
        EXPECT_GT(entry.workingSet, 0u) << entry.name;
        privateBytes += entry.privateBytes;
        workingSet += entry.workingSet;
    }
    EXPECT_EQ(usage->privateBytes, privateBytes);
    EXPECT_EQ(usage->workingSet, workingSet);
    process.kill();
    process.wait();
    EXPECT_EQ(process.pid(), 0u);
    EXPECT_FALSE(process.usage().has_value());
}

TEST(BuildProcess, FullSpeedTurnsPowerThrottlingOff) {
    for (const bool fullSpeed : {false, true}) {
        Process process;
        ProcessOptions options;
        options.rawCommandLine = "cmd.exe /d /c \"exit 0\"";
        options.suspended = true;   // it is there to be looked at
        options.fullSpeed = fullSpeed;
        std::string error;
        ASSERT_TRUE(process.start(options, {}, {}, error)) << error;
        const HANDLE handle = ::OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, process.pid());
        ASSERT_NE(handle, nullptr);
        PROCESS_POWER_THROTTLING_STATE state{PROCESS_POWER_THROTTLING_CURRENT_VERSION, 0, 0};
        EXPECT_TRUE(::GetProcessInformation(handle, ProcessPowerThrottling, &state, sizeof(state))) << ::GetLastError();
        ::CloseHandle(handle);
        EXPECT_EQ((state.ControlMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0, fullSpeed);
        EXPECT_EQ(state.StateMask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED, 0u);
        process.kill();
        process.wait();
    }
}

TEST(BuildProcess, ASuspendedStartRunsWhenResumed) {
    Process process;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"echo ran\"";
    options.suspended = true;
    std::atomic<bool> ran{false};
    std::atomic<int> exitCode{-1};
    std::string error;
    EXPECT_FALSE(process.resume()) << "nothing to resume";
    ASSERT_TRUE(process.start(options, [&](const std::string&) { ran = true; }, [&](int code) { exitCode = code; }, error)) << error;
    EXPECT_NE(process.pid(), 0u);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(ran);
    EXPECT_TRUE(process.running());
    EXPECT_TRUE(process.resume());
    EXPECT_FALSE(process.resume()) << "only once";
    process.wait();
    EXPECT_TRUE(ran);
    EXPECT_EQ(exitCode, 0);

    // Ended without having run.
    ran = false;
    ASSERT_TRUE(process.start(options, [&](const std::string&) { ran = true; }, [&](int code) { exitCode = code; }, error)) << error;
    process.kill();
    EXPECT_FALSE(process.resume());
    process.wait();
    EXPECT_FALSE(ran);
    EXPECT_EQ(exitCode, Process::kKilledExitCode);
}

TEST(BuildProcess, UsageIsWithinFivePercentOfAKnownLoad) {
    // usage_load holds 100 MB and keeps one core busy.
    Process process;
    ProcessOptions options;
    options.args = {USAGE_LOAD_EXE};
    options.lowPriority = false;
    std::atomic<bool> ready{false};
    std::string error;
    ASSERT_TRUE(process.start(options, [&](const std::string&) { ready = true; }, nullptr, error)) << error;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!ready && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(ready);
    double cores = 0.0;
    for (int attempt = 0; attempt < 5 && (cores < 0.95 || cores > 1.05); ++attempt) {   // other programs can take the core for a while
        const std::optional<ProcessUsage> before = process.usage();
        const auto from = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const std::optional<ProcessUsage> after = process.usage();
        const auto to = std::chrono::steady_clock::now();
        ASSERT_TRUE(before && after);
        cores = std::chrono::duration<double>(after->cpuTime - before->cpuTime).count() / std::chrono::duration<double>(to - from).count();
        const double megabytes = static_cast<double>(after->privateBytes) / (1 << 20);
        EXPECT_NEAR(megabytes, 100.0, 5.0);
    }
    EXPECT_NEAR(cores, 1.0, 0.05);
}

TEST(BuildProcess, ReadingUsageFourTimesASecondCostsUnderHalfAPercentOfACore) {
    Process process;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"";
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
    ASSERT_TRUE(usageWith(process, "ping.exe").has_value());
    const auto threadTime = [] {
        FILETIME created{};
        FILETIME ended{};
        FILETIME kernel{};
        FILETIME user{};
        ::GetThreadTimes(::GetCurrentThread(), &created, &ended, &kernel, &user);
        return static_cast<double>(kernel.dwLowDateTime) + kernel.dwHighDateTime * 4294967296.0 + user.dwLowDateTime + user.dwHighDateTime * 4294967296.0;
    };
    const int readings = 2000;   // many: thread times go in steps of 16 ms
    const double before = threadTime();
    for (int i = 0; i < readings; ++i) {
        ASSERT_TRUE(process.usage().has_value());
    }
    const double seconds = (threadTime() - before) / 1e7 / readings;
    const double cores = seconds * 4.0;
    std::printf("usage(): %.0f us; four a second: %.3f %% of a core\n", seconds * 1e6, cores * 100.0);
    EXPECT_LT(cores, 0.005);
}

TEST(BuildProcess, UsageCountsTheCpuTimeOfAChildThatHasEnded) {
    // An inner cmd counts for a while and ends; then ping runs.
    Process process;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"cmd /d /c for /l %i in (1,1,300000) do @rem & ping -n 30 127.0.0.1 >nul\"";
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
    const std::optional<ProcessUsage> usage = usageWith(process, "ping.exe");
    ASSERT_TRUE(usage.has_value());
    std::chrono::nanoseconds running{0};
    for (const ProcessUsage::Entry& entry : usage->processes) {
        running += entry.cpuTime;
    }
    EXPECT_GT(usage->cpuTime - running, std::chrono::milliseconds(50)) << "running: " << running.count() << " ns";
}

TEST(BuildProcess, UsageOnAnotherThreadDoesNotHoldUpKill) {
    for (int run = 0; run < 5; ++run) {
        Process process;
        ProcessOptions options;
        options.rawCommandLine = "cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"";
        std::string error;
        ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
        std::atomic<bool> stop{false};
        std::atomic<int> readings{0};
        std::thread reader([&] {
            while (!stop) {
                if (process.usage()) {
                    ++readings;
                }
            }
        });
        const bool started = usageWith(process, "ping.exe").has_value();
        const auto t0 = std::chrono::steady_clock::now();
        process.kill();
        process.wait();
        const auto took = std::chrono::steady_clock::now() - t0;
        stop = true;
        reader.join();
        EXPECT_TRUE(started);
        EXPECT_GT(readings, 0);
        EXPECT_LT(took, std::chrono::seconds(5));
        EXPECT_FALSE(process.usage().has_value());
    }
}

TEST(BuildProcess, AHelperLeftRunningDoesNotKeepTheRunGoing) {
    // `start /b` leaves ping holding the output pipe after cmd exits (like mspdbsrv after a build).
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"start /b ping -n 20 127.0.0.1 >nul & echo done\"";
    std::vector<std::string> lines;
    std::string error;
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_EQ(runAndCapture(options, lines, error), 0) << error;
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
}

TEST(BuildProcess, InputReachesTheChildAndClosingItEndsTheChild) {
    Process process;
    std::mutex m;
    std::vector<std::string> lines;
    std::atomic<bool> exited{false};
    ProcessOptions options;
    options.rawCommandLine = "findstr \"^\"";   // copies stdin to stdout until EOF
    options.input = true;
    std::string error;
    ASSERT_TRUE(process.start(options, [&](const std::string& l) {
        std::lock_guard<std::mutex> lock(m);
        lines.push_back(l);
    }, [&](int) { exited = true; }, error)) << error;
    EXPECT_TRUE(process.write("alpha\nbeta\n"));
    process.closeInput();
    process.wait();
    EXPECT_TRUE(exited);
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_EQ(lines[0], "alpha");
    EXPECT_EQ(lines[1], "beta");
    EXPECT_FALSE(process.write("late\n"));   // the child and its input are gone
}

TEST(BuildProcess, ErrorLinesCanArriveApart) {
    std::vector<std::string> out;
    std::vector<std::string> err;
    std::mutex m;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"echo out& echo err 1>&2\"";
    options.errorLines = [&](const std::string& l) {
        std::lock_guard<std::mutex> lock(m);
        err.push_back(l);
    };
    Process process;
    std::string error;
    ASSERT_TRUE(process.start(options, [&](const std::string& l) {
        std::lock_guard<std::mutex> lock(m);
        out.push_back(l);
    }, nullptr, error)) << error;
    process.wait();
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(out[0], "out");
    ASSERT_EQ(err.size(), 1u);
    EXPECT_EQ(err[0], "err ");
}

TEST(BuildProcess, ALineOverTheLimitIsDroppedAndTheNextOneArrives) {
    // findstr echoes what we write: a 3000-byte line, then a short one, then an over-long last line without a newline.
    Process process;
    std::mutex m;
    std::vector<std::string> lines;
    std::vector<size_t> dropped;
    ProcessOptions options;
    options.rawCommandLine = "findstr \"^\"";
    options.input = true;
    options.maxLineBytes = 1000;
    options.oversizeLine = [&](size_t n) {
        std::lock_guard<std::mutex> lock(m);
        dropped.push_back(n);
    };
    std::string error;
    ASSERT_TRUE(process.start(options, [&](const std::string& l) {
        std::lock_guard<std::mutex> lock(m);
        lines.push_back(l);
    }, nullptr, error)) << error;
    EXPECT_TRUE(process.write(std::string(3000, 'x') + "\nshort\n" + std::string(1500, 'y')));
    process.closeInput();
    process.wait();
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0], "short");
    ASSERT_EQ(dropped.size(), 2u);
    EXPECT_GE(dropped[0], 3000u);
    EXPECT_GE(dropped[1], 1500u);
}

// The messages of a host's agent take this way: it used to look for output every 15 ms.
TEST(BuildProcess, OutputArrivesWhenItIsWritten) {
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /v:on /c \"for /l %i in (1,1,60) do @(set /p x= & echo !x!)\"";
    options.input = true;
    std::mutex mutex;
    std::condition_variable changed;
    std::size_t lines = 0;
    Process process;
    std::string error;
    ASSERT_TRUE(process.start(options, [&](const std::string&) {
        std::lock_guard<std::mutex> lock(mutex);
        ++lines;
        changed.notify_all();
    }, {}, error)) << error;
    double best = 1000;   // of many: the computer may be busy
    for (std::size_t i = 1; i <= 60; ++i) {
        const auto start = std::chrono::steady_clock::now();
        ASSERT_TRUE(process.write("x\r\n"));
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(20), [&]() { return lines >= i; }));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        best = i > 1 && ms < best ? ms : best;
    }
    process.wait();
    EXPECT_LT(best, 5.0);
}

// Both pipes to the last byte, however soon after it the program ends.
TEST(BuildProcess, NothingIsLostWhenTheProgramEnds) {
    for (int run = 0; run < 15; ++run) {
        std::string out;
        std::string errors;
        ProcessOptions options;
        options.rawCommandLine = "cmd.exe /d /c \"for /l %i in (1,1,400) do @(echo out %i& echo err %i 1>&2)\"";
        options.rawOutput = [&out](const char* data, std::size_t size) { out.append(data, size); };
        options.rawErrors = [&errors](const char* data, std::size_t size) { errors.append(data, size); };
        Process process;
        std::string error;
        int code = -1;
        ASSERT_TRUE(process.start(options, {}, [&code](int exitCode) { code = exitCode; }, error)) << error;
        process.wait();
        EXPECT_EQ(code, 0);
        EXPECT_EQ(std::count(out.begin(), out.end(), '\n'), 400);
        EXPECT_EQ(std::count(errors.begin(), errors.end(), '\n'), 400);
        EXPECT_NE(out.find("out 400"), std::string::npos);
        EXPECT_NE(errors.find("err 400"), std::string::npos);
    }
}

TEST(BuildProcess, WriteWithoutInputFails) {
    Process process;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"ping -n 3 127.0.0.1 >nul\"";
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
    EXPECT_FALSE(process.write("x\n"));
    process.kill();
}

TEST(BuildProcess, KillReleasesAWriteBlockedOnAFullPipe) {
    // The child never reads stdin; 4 MB overfills the 1 MB pipe, so write() blocks until kill().
    Process process;
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"";
    options.input = true;
    std::string error;
    ASSERT_TRUE(process.start(options, nullptr, nullptr, error)) << error;
    std::atomic<bool> writeDone{false};
    std::atomic<bool> writeOk{true};
    std::thread writer([&]() {
        writeOk = process.write(std::string(4u << 20, 'x'));
        writeDone = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_FALSE(writeDone);
    const auto t0 = std::chrono::steady_clock::now();
    process.kill();
    writer.join();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
    EXPECT_FALSE(writeOk);
    process.wait();
}

// ---- a real build ----

namespace {

bool haveVisualStudio() {
    static const bool have = !findVisualStudio().empty();
    return have;
}

fs::path devEnvCache() {
    return fs::temp_directory_path() / "cppbuild_tests_devenv.txt";
}

void writeProject(const TempDir& dir, const std::string& mainCpp) {
    dir.write("CMakePresets.json", R"({"version": 3, "configurePresets": [
      {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}",
       "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]})");
    dir.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    dir.write("main.cpp", mainCpp);
}

} // namespace

TEST(BuildDevEnvironment, CapturesTheCompilerAndCachesIt) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    const fs::path cache = dir.path() / "devenv.txt";
    std::string error;
    const auto first = captureDevEnvironment(cache, error);
    ASSERT_TRUE(first) << error;
    EXPECT_TRUE(fs::exists(cache));
    const Environment env = first->apply(currentEnvironment());
    EXPECT_FALSE(findOnPath("cl", env).empty());
    const auto t0 = std::chrono::steady_clock::now();
    const auto second = captureDevEnvironment(cache, error);
    ASSERT_TRUE(second);
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(2));   // from the cache (vswhere only)
    EXPECT_EQ(second->changes, first->changes);
}

TEST(BuildSessionTest, ANinjaBuildReportsItsErrorAndThenSucceedsWhenFixed) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    writeProject(dir, "int main()\n{\n    return missing;\n}\n");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    ASSERT_EQ(session.selected(), "ninja-debug");
    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    EXPECT_FALSE(session.start(Action::Build, "", error));   // one at a time
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    Status status = session.status();
    std::size_t next = 0;
    std::string all;
    for (const std::string& l : session.output(0, next)) {
        all += l + "\n";
    }
    EXPECT_FALSE(status.succeeded) << all;
    EXPECT_EQ(status.errors, 1u) << all;
    const std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_EQ(problems.size(), 1u) << all;
    EXPECT_EQ(problems[0].file, (dir.path() / "main.cpp").lexically_normal());
    EXPECT_EQ(problems[0].line, 3u);
    EXPECT_EQ(problems[0].code, "C2065");
    EXPECT_TRUE(fs::exists(dir.path() / "out" / "ninja-debug" / "CMakeCache.txt"));   // configured first
    EXPECT_TRUE(fs::exists(dir.path() / "out" / "ninja-debug" / "compile_commands.json"));   // for the editor's flags

    dir.write("main.cpp", "int main()\n{\n    return 0;\n}\n");
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    status = session.status();
    EXPECT_TRUE(status.succeeded) << status.summary;
    EXPECT_TRUE(session.diagnostics().empty());
    EXPECT_TRUE(fs::exists(dir.path() / "out" / "ninja-debug" / "tiny.exe"));
    EXPECT_NE(status.summary.find("Build succeeded"), std::string::npos) << status.summary;
}

TEST(BuildSessionTest, ALinkThatFailsBecauseTheProgramRunsSaysSo) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    writeProject(dir, "#include <cstdio>\nint main()\n{\n    return std::getchar();\n}\n");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    ASSERT_TRUE(session.status().succeeded) << session.status().summary;

    Process program;
    ProcessOptions options;
    options.args = {(dir.path() / "out" / "ninja-debug" / "tiny.exe").u8string()};
    options.input = true;   // it waits for a key
    ASSERT_TRUE(program.start(options, [](const std::string&) {}, [](int) {}, error)) << error;
    dir.write("main.cpp", "#include <cstdio>\nint main()\n{\n    return std::getchar() + 1;\n}\n");
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_FALSE(session.status().succeeded);
    EXPECT_EQ(session.status().errors, 1u) << session.status().summary;
    const std::string why = "tiny.exe is in use by tiny.exe (process " + std::to_string(program.pid()) + ")";
    const std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_FALSE(problems.empty());
    EXPECT_NE(problems[0].message.find(why), std::string::npos) << problems[0].code << " " << problems[0].message;
    std::size_t next = 0;
    const std::vector<std::string> output = session.output(0, next);
    EXPECT_TRUE(std::any_of(output.begin(), output.end(), [&](const std::string& l) { return l.rfind(why, 0) == 0; }));

    program.kill();
    program.wait();
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_TRUE(session.status().succeeded) << session.status().summary;
}

TEST(FileUsers, AFileNobodyUsesHasNoneAndThisProgramUsesItself) {
    wchar_t self[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::vector<FileUser> users = usersOf(self);
    EXPECT_TRUE(std::any_of(users.begin(), users.end(), [](const FileUser& u) { return u.pid == ::GetCurrentProcessId(); }));

    Diagnostic d;
    d.code = "LNK1104";
    d.message = "cannot open file '" + fs::path(self).filename().u8string() + "'";
    EXPECT_NE(whyNotWritten(d, {fs::path(self).parent_path()}).find("this codetools window"), std::string::npos);
    EXPECT_EQ(whyNotWritten(d, {}), "") << "not found without its folder";
    d.code = "LNK1168";
    d.message = "cannot open " + fs::path(self).u8string() + " for writing";
    EXPECT_NE(whyNotWritten(d, {}), "");
    d.code = "LNK2019";
    EXPECT_EQ(whyNotWritten(d, {}), "") << "another kind of error";

    TempDir dir;
    dir.write("free.exe", "x");
    EXPECT_TRUE(usersOf(dir.path() / "free.exe").empty());
    d.code = "LNK1104";
    d.message = "cannot open file 'free.exe'";
    EXPECT_EQ(whyNotWritten(d, {dir.path()}), "");
    d.message = "cannot open file 'none.lib'";
    EXPECT_EQ(whyNotWritten(d, {dir.path()}), "");
}

TEST(BuildSessionTest, CancelStopsARunningConfigure) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    writeProject(dir, "int main() { return 0; }\n");
    // A configure that would take a minute: execute_process sleeping.
    dir.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny NONE)\nexecute_process(COMMAND ${CMAKE_COMMAND} -E sleep 60)\n");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    std::string error;
    ASSERT_TRUE(session.start(Action::Configure, "", error)) << error;
    // Let it reach the sleep.
    for (int i = 0; i < 200 && session.status().running; ++i) {
        std::size_t next = 0;
        bool configuring = false;
        for (const std::string& l : session.output(0, next)) {
            configuring = configuring || l.find("--preset") != std::string::npos;
        }
        if (configuring) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    const auto t0 = std::chrono::steady_clock::now();
    session.cancel();
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(10)));
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(10));
    const Status status = session.status();
    EXPECT_TRUE(status.cancelled);
    EXPECT_FALSE(status.succeeded);
    EXPECT_EQ(status.summary, "Configure cancelled");
}

TEST(BuildSessionTest, AFolderWithoutPresetsBuildsWithTheDefaultAndListsItsTargets) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    dir.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(two CXX)\nadd_executable(one one.cpp)\n"
                                "add_executable(other other.cpp)\nadd_library(lib STATIC lib.cpp)\n");
    dir.write("one.cpp", "int main() { return 0; }\n");
    dir.write("other.cpp", "int main() { return 1; }\n");
    dir.write("lib.cpp", "int f() { return 2; }\n");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    ASSERT_EQ(session.selected(), "default-debug");
    EXPECT_TRUE(session.targets().empty());   // not configured yet
    EXPECT_TRUE(session.selectTarget("anything"));   // kept until targets are known

    std::string error;
    ASSERT_TRUE(session.start(Action::Configure, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    ASSERT_TRUE(session.status().succeeded) << session.status().summary;
    const std::vector<TargetInfo> targets = session.targets();
    std::vector<std::string> names;
    for (const TargetInfo& t : targets) {
        names.push_back(t.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"one", "other", "lib"}));   // applications first
    EXPECT_EQ(targets[0].kind, "application");
    const std::shared_ptr<const cmakemodel::Model> model = session.model();
    ASSERT_NE(model, nullptr);
    ASSERT_NE(model->find("lib"), nullptr);
    EXPECT_EQ(model->find("lib")->defined.line, 5);   // where CMakeEditService edits it
    EXPECT_EQ(fs::path(targets[0].artifact), (dir.path() / "out" / "build" / "default-debug" / "one.exe").lexically_normal());
    EXPECT_FALSE(session.selectTarget("nope"));

    // The selected target is what a build builds; "all" overrides it.
    ASSERT_TRUE(session.selectTarget("other"));
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    EXPECT_EQ(session.status().target, "other");
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_TRUE(session.status().succeeded) << session.status().summary;
    EXPECT_TRUE(fs::exists(dir.path() / "out" / "build" / "default-debug" / "other.exe"));
    EXPECT_FALSE(fs::exists(dir.path() / "out" / "build" / "default-debug" / "one.exe"));
    ASSERT_TRUE(session.start(Action::Build, "all", error)) << error;
    EXPECT_EQ(session.status().target, "");
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_TRUE(fs::exists(dir.path() / "out" / "build" / "default-debug" / "one.exe"));

    // Another preset has its own (here: none yet) targets.
    ASSERT_TRUE(session.select("default-release"));
    EXPECT_TRUE(session.targets().empty());
    EXPECT_EQ(session.model(), nullptr);
}

TEST(BuildSessionTest, APresetThatTurnsCompileCommandsOffIsLeftAlone) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    TempDir dir;
    writeProject(dir, "int main() { return 0; }\n");
    dir.write("CMakePresets.json", R"({"version": 3, "configurePresets": [
      {"name": "quiet", "generator": "Ninja", "binaryDir": "${sourceDir}/out/quiet",
       "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug", "CMAKE_EXPORT_COMPILE_COMMANDS": "OFF"}}]})");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_TRUE(session.status().succeeded) << session.status().summary;
    EXPECT_FALSE(fs::exists(dir.path() / "out" / "quiet" / "compile_commands.json"));
    // And with no database to wait for, a second build does not configure again.
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    std::size_t next = 0;
    bool configured = false;
    for (const std::string& l : session.output(session.status().firstLine, next)) {
        configured = configured || l.find("--preset") != std::string::npos;
    }
    EXPECT_FALSE(configured);
}

TEST(BuildSessionTest, NothingToBuildWithoutPresets) {
    TempDir dir;
    BuildSession session;
    session.setFolder(dir.path());
    std::string error;
    EXPECT_FALSE(session.start(Action::Build, "", error));
    EXPECT_NE(error.find("CMakeLists.txt"), std::string::npos);
}

// ---- the user's folders for every project ----

namespace {

// Puts the process-wide folders back.
struct DirectoriesGuard {
    DirectoriesGuard() = default;
    DirectoriesGuard(const DirectoriesGuard&) = delete;
    ~DirectoriesGuard() { setDirectories({}); }
};

std::string buildOutput(BuildSession& session) {
    std::size_t next = 0;
    std::string out;
    for (const std::string& l : session.output(session.status().firstLine, next)) {
        out += l + "\n";
    }
    return out;
}

} // namespace

TEST(BuildDirectories, ListsAreReadAndWhatIsNoFolderIsLeftOut) {
    TempDir dir;
    fs::create_directories(dir.path() / "one two");
    fs::create_directories(dir.path() / "b");
    dir.write("file.txt", "");
    const std::string root = dir.path().u8string();
    std::vector<std::string> problems;
    const Directories read = readDirectories({" \"" + root + "\\one two\" ;; " + root + "/b/../b;", root + "\\none;relative\\b", root + "\\file.txt",
                                              "newui = " + root + "\\b; =" + root + ";" + root + "\\b;x=" + root + "\\none"},
                                             problems);
    EXPECT_EQ(read.tools, (std::vector<fs::path>{dir.path() / "one two", dir.path() / "b"}));
    EXPECT_TRUE(read.includes.empty());
    EXPECT_TRUE(read.libraries.empty()) << "a file is no folder";
    EXPECT_EQ(read.named, (std::map<std::string, fs::path>{{"newui", dir.path() / "b"}}));
    ASSERT_EQ(problems.size(), 6u);
    EXPECT_EQ(problems[0], "Include folders: there is no folder " + root + "\\none; it is left out");
    EXPECT_EQ(problems[1], "Include folders: relative\\b is not a full path; it is left out");

    problems.clear();
    EXPECT_EQ(readDirectories({}, problems), Directories());
    EXPECT_TRUE(problems.empty());
}

TEST(BuildDirectories, ToolsComeFirstIncludesAndLibrariesLast) {
    Directories d;
    d.tools = {"C:\\t1", "C:\\t2"};
    d.includes = {"C:\\i"};
    d.libraries = {"C:\\l"};
    const Environment env = d.apply({{"Path", "C:\\Windows"}, {"INCLUDE", "C:\\vc;"}});
    EXPECT_EQ(env.at("PATH"), "C:\\t1;C:\\t2;C:\\Windows");
    EXPECT_EQ(env.at("INCLUDE"), "C:\\vc;C:\\i");
    EXPECT_EQ(env.at("LIB"), "C:\\l");
    EXPECT_EQ(Directories().apply({{"PATH", "x;"}}), (Environment{{"PATH", "x;"}})) << "nothing set, nothing changed";
}

TEST(BuildDirectories, ABuildUsesThemFromItsNextRun) {
    if (!haveVisualStudio()) {
        GTEST_SKIP() << "no Visual Studio with the C++ tools";
    }
    DirectoriesGuard guard;
    TempDir dir;
    // A library with its header, neither known to the project that needs them.
    TempDir library;
    writeProject(library, "int main() { return 0; }\n");
    library.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(extra STATIC extra.cpp)\n");
    library.write("extra.cpp", "int extra() { return 7; }\n");
    library.write("include/extra.h", "#pragma once\nint extra();\n");
    std::string error;
    {
        BuildSession session(devEnvCache());
        session.setFolder(library.path());
        ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
        ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
        ASSERT_TRUE(session.status().succeeded) << buildOutput(session);
    }
    writeProject(dir, "#include <extra.h>\nint main() { return extra() == 7 ? 0 : 1; }\n");
    dir.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\ntarget_link_libraries(tiny PRIVATE extra.lib)\n"
                                "find_program(MINE mine_only)\nmessage(STATUS \"mine: ${MINE}\")\n");
    dir.write("tools/mine_only.exe", "");
    BuildSession session(devEnvCache());
    session.setFolder(dir.path());
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_FALSE(session.status().succeeded);
    EXPECT_NE(buildOutput(session).find("mine: MINE-NOTFOUND"), std::string::npos) << buildOutput(session);

    std::vector<std::string> problems;
    setDirectories(readDirectories({(dir.path() / "tools").u8string(), (library.path() / "include").u8string(),
                                    (library.path() / "out" / "ninja-debug").u8string(), ""}, problems));
    EXPECT_TRUE(problems.empty());
    ASSERT_TRUE(session.start(Action::Configure, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_NE(buildOutput(session).find("tools/mine_only.exe"), std::string::npos) << buildOutput(session);
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::minutes(3)));
    EXPECT_TRUE(session.status().succeeded) << buildOutput(session);
}
