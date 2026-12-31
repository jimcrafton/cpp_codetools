// Recordings as files: damaged ones, and a real one made by Visual Studio's collector (skipped without it).
#include <profile/pdbsymbols.h>
#include <profile/recording.h>

#include <build/devenv.h>
#include <build/process.h>

#include <gtest/gtest.h>

#include "tempfolder.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string messageOf(const std::filesystem::path& file) {
    try {
        profile::readRecording(file);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "read";
}

double share(const profile::Report& report, const std::string& function) {
    for (const profile::FunctionRow& row : report.rows) {
        if (row.function.size() >= function.size() && row.function.compare(row.function.size() - function.size(), function.size(), function) == 0) {
            return 100.0 * static_cast<double>(row.total) / static_cast<double>(report.samples);
        }
    }
    return 0.0;
}

// The session number of Visual Studio's collector is the machine's, not ours: one that nobody else uses.
constexpr const char* kSession = "83";

} // namespace

TEST(ProfileRecording, SaysWhatIsWrongWithAFile) {
    const TempFolder folder("profile_files");
    EXPECT_EQ(messageOf(folder.path() / "none.etl"), "there is no such file");
    folder.write("empty.diagsession", "");
    EXPECT_NE(messageOf(folder.path() / "empty.diagsession").find("isn't a zip"), std::string::npos);
    folder.write("text.diagsession", std::string(100000, 'x'));
    EXPECT_NE(messageOf(folder.path() / "text.diagsession").find("isn't a zip"), std::string::npos);
    folder.write("text.etl", std::string(100000, 'x'));
    EXPECT_NE(messageOf(folder.path() / "text.etl").find("can't read the trace"), std::string::npos);
    // A zip of nothing.
    folder.write("zip.diagsession", std::string("PK\5\6", 4) + std::string(18, '\0'));
    EXPECT_NE(messageOf(folder.path() / "zip.diagsession").find("no .etl"), std::string::npos);
}

TEST(ProfileRecording, ARealOneGivesTheKnownShares) {
    const std::filesystem::path collector = build::findVisualStudio() / "Team Tools" / "DiagnosticsHub" / "Collector";
    if (!std::filesystem::exists(collector / "VSDiagnostics.exe")) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    const TempFolder folder("profile_real");
    build::Process load;
    build::ProcessOptions options;
    options.args = {PROFILE_LOAD_EXE};
    options.lowPriority = false;
    std::atomic<bool> ready{false};
    std::string error;
    ASSERT_TRUE(load.start(options, [&](const std::string&) { ready = true; }, nullptr, error)) << error;
    for (int i = 0; i < 1000 && !ready; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(ready);
    const unsigned long pid = load.pid();
    const auto collect = [&](const std::vector<std::string>& arguments) {
        build::ProcessOptions run;
        run.args = {(collector / "VSDiagnostics.exe").u8string()};
        run.args.insert(run.args.end(), arguments.begin(), arguments.end());
        std::vector<std::string> lines;
        const int code = build::runAndCapture(run, lines, error);
        for (const std::string& line : lines) {
            error += line + "\n";
        }
        return code;
    };
    const std::filesystem::path file = folder.path() / "recording.diagsession";
    ASSERT_EQ(collect({"start", kSession, "/attach:" + std::to_string(pid), "/loadConfig:" + (collector / "AgentConfigs" / "CpuUsageHigh.json").u8string(),
                       "/scratchLocation:" + folder.path().u8string()}), 0) << error;
    std::this_thread::sleep_for(std::chrono::seconds(3));
    ASSERT_EQ(collect({"stop", kSession, "/output:" + file.u8string()}), 0) << error;
    load.kill();
    load.wait();

    const profile::Trace trace = profile::readRecording(file);
    EXPECT_EQ(trace.busiestProcess(), pid);
    EXPECT_EQ(trace.sampleNs, 250000u);
    EXPECT_EQ(trace.lostEvents, 0u);
    profile::PdbSymbols symbols({});
    const profile::Report report = profile::makeReport(trace, symbols);
    EXPECT_EQ(report.process, "profile_load.exe");
    EXPECT_GT(report.samples, 4000u);
    EXPECT_NEAR(share(report, "threeParts"), 75.0, 3.0);
    EXPECT_NEAR(share(report, "onePart"), 25.0, 3.0);
    EXPECT_GT(share(report, "main"), 98.0);
    EXPECT_EQ(share(report, "inlinedStep"), 0.0);
    EXPECT_TRUE(symbols.problems().empty());
    profile::ReportOptions inlined;
    inlined.inlined = true;
    const profile::Report withInlined = profile::makeReport(trace, symbols, inlined);
    EXPECT_GT(share(withInlined, "inlinedStep"), 60.0);
    for (const profile::FunctionRow& row : report.rows) {
        if (row.function == "threeParts") {
            EXPECT_NE(row.file.find("profile_load.cpp"), std::string::npos) << row.file;
            EXPECT_NE(row.line, 0u);
        }
    }

    // A PDB of another build is named, not used. Beside the exe is the right one, so it is still found.
    std::filesystem::copy_file(OTHER_PDB, folder.path() / "profile_load.pdb");
    profile::PdbSymbols other({folder.path()});
    EXPECT_NEAR(share(profile::makeReport(trace, other), "threeParts"), 75.0, 3.0);
    EXPECT_TRUE(other.problems().empty());
    profile::Trace moved = trace;
    for (profile::Module& module : moved.modules) {
        module.path = "\\Device\\Nowhere\\" + module.name();
        module.pdbPath = "\\\\server\\share\\profile_load.pdb";   // never followed
    }
    profile::PdbSymbols wrong({folder.path()});
    EXPECT_EQ(share(profile::makeReport(moved, wrong), "threeParts"), 0.0);
    ASSERT_FALSE(wrong.problems().empty());
    EXPECT_NE(wrong.problems().front().find("doesn't match"), std::string::npos) << wrong.problems().front();

    // Cut off or changed anywhere, it is refused with a message.
    std::ifstream in(file, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    folder.write("cut.diagsession", bytes.substr(0, bytes.size() / 2));
    EXPECT_NE(messageOf(folder.path() / "cut.diagsession"), "read");
    folder.write("tail.diagsession", bytes.substr(bytes.size() / 2));
    EXPECT_NE(messageOf(folder.path() / "tail.diagsession"), "read");
    std::string changed = bytes;
    changed[changed.size() / 2] = static_cast<char>(changed[changed.size() / 2] ^ 0x55);
    folder.write("changed.diagsession", changed);
    EXPECT_NE(messageOf(folder.path() / "changed.diagsession").find("damaged"), std::string::npos);
}
