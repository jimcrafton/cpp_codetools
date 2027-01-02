// Debug > Profile without its window: the order of what is run, with a stand-in for the collector and for codetools_profile
// (fixtures/profile_stub.cpp), one real recording (skipped without Visual Studio's collector), and the folder profiles are kept in.
#include <profile/ProfileRecorder.h>
#include <profile/ProfileStore.h>

#include <build/devenv.h>
#include <build/process.h>

#include <gtest/gtest.h>

#include "tempfolder.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using codetools::ProfileRecorder;
using codetools::ProfileStore;
using namespace std::chrono_literals;

class Recording {
public:
    Recording() : folder("profile_recorder") {
        ::SetEnvironmentVariableA("PROFILE_STUB_DIR", folder.path().string().c_str());
        job.collector = PROFILE_STUB_EXE;
        job.converter = PROFILE_STUB_EXE;
        job.pid = 4242;
        job.file = folder.path() / "kept" / "a.ctprofile";
        job.raw = folder.path() / "kept" / "latest.diagsession";
        job.symbols = folder.path();
        job.preset = "ninja-release";
        job.note = "a note";
        job.limit = 60s;
    }
    void start() {
        ProfileRecorder::Handlers handlers;
        handlers.recording = [this]() { say("recording"); };
        handlers.stopping = [this](bool limit) { say(limit ? "limit" : "stopping"); };
        handlers.done = [this](const ProfileRecorder::Result& made) {
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                result = made;
            }
            say("done");
        };
        recorder.start(job, handlers);
    }
    bool waitFor(const std::string& what) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, 30s, [&]() { return said_.find(what) != std::string::npos; });
    }
    std::string said() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return said_;
    }
    std::vector<std::string> calls() const {
        std::ifstream in(folder.path() / "calls.txt");
        std::vector<std::string> lines;
        for (std::string line; std::getline(in, line);) {
            lines.push_back(line);
        }
        return lines;
    }
    std::string commands() const {
        std::string all;
        for (const std::string& call : calls()) {
            all += call.substr(0, call.find('|')) + " ";
        }
        return all;
    }
    bool waitForCall(const std::string& commandsSoFar) const {
        for (int i = 0; i < 1000; ++i) {
            if (commands() == commandsSoFar) {
                return true;
            }
            std::this_thread::sleep_for(10ms);
        }
        return false;
    }
    bool workLeft() const {
        for (const auto& entry : std::filesystem::directory_iterator(folder.path() / "kept")) {
            if (entry.is_directory()) {
                return true;
            }
        }
        return false;
    }

    TempFolder folder;
    ProfileRecorder::Job job;
    ProfileRecorder::Result result;
    std::mutex mutex_;   // before the recorder: its thread uses them to the end
    std::condition_variable changed_;
    std::string said_;
    ProfileRecorder recorder;

private:
    void say(const std::string& what) {
        const std::lock_guard<std::mutex> lock(mutex_);
        said_ += what + " ";
        changed_.notify_all();
    }
};

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST(ProfileRecorder, RecordsUntilFinishedThenMakesTheFile) {
    Recording test;
    test.start();
    ASSERT_TRUE(test.waitFor("recording"));
    EXPECT_EQ(test.commands(), "start update ") << "the program runs once the collector is there";
    test.recorder.finish();
    ASSERT_TRUE(test.waitFor("done"));
    EXPECT_EQ(test.said(), "recording stopping done ");
    EXPECT_EQ(test.commands(), "start update stop convert ");
    const std::vector<std::string> calls = test.calls();
    EXPECT_TRUE(has(calls[0], "|/attach:4242|")) << calls[0];
    EXPECT_TRUE(has(calls[0], "CpuUsageHigh.json")) << calls[0];
    EXPECT_TRUE(has(calls[1], "|/lifetimeProcess:" + std::to_string(::GetCurrentProcessId()))) << calls[1];
    EXPECT_TRUE(has(calls[3], "latest.diagsession|--pid|4242|")) << calls[3];
    EXPECT_TRUE(has(calls[3], "|--preset|ninja-release")) << calls[3];
    EXPECT_TRUE(has(calls[3], "|--note|a note")) << calls[3];
    EXPECT_FALSE(has(calls[3], "--commit")) << calls[3];
    EXPECT_EQ(test.result.error, "");
    EXPECT_EQ(test.result.file, test.job.file);
    EXPECT_TRUE(std::filesystem::exists(test.job.file));
    EXPECT_TRUE(std::filesystem::exists(test.job.raw));
    EXPECT_FALSE(test.workLeft());

    // Again, with the same recorder: the raw recording is replaced.
    test.job.file = test.folder.path() / "kept" / "b.ctprofile";
    test.said_.clear();
    test.start();
    ASSERT_TRUE(test.waitFor("recording"));
    test.recorder.finish();
    ASSERT_TRUE(test.waitFor("done"));
    EXPECT_EQ(test.result.error, "");
    EXPECT_TRUE(std::filesystem::exists(test.job.file));
}

TEST(ProfileRecorder, TheLimitEndsIt) {
    Recording test;
    test.job.limit = 100ms;
    test.start();
    ASSERT_TRUE(test.waitFor("done"));
    EXPECT_EQ(test.said(), "recording limit done ");
    EXPECT_EQ(test.result.file, test.job.file);
}

TEST(ProfileRecorder, AProgramStoppedBeforeItRanLeavesNothing) {
    Recording test;
    test.folder.write("start.slow", "");
    test.start();
    ASSERT_TRUE(test.waitForCall("start "));
    test.recorder.drop();
    ASSERT_TRUE(test.waitFor("done"));
    EXPECT_FALSE(has(test.said(), "recording"));
    EXPECT_EQ(test.commands(), "start update stop ");
    EXPECT_EQ(test.result.error, "");
    EXPECT_TRUE(test.result.file.empty());
    EXPECT_FALSE(std::filesystem::exists(test.job.raw));
    EXPECT_FALSE(test.workLeft());
}

TEST(ProfileRecorder, SaysWhatWentWrong) {
    {
        Recording test;
        test.folder.write("start.fail", "");
        test.start();
        ASSERT_TRUE(test.waitFor("done"));
        EXPECT_EQ(test.said(), "done ") << "the program is never let go";
        EXPECT_EQ(test.commands(), "start stop ");
        EXPECT_TRUE(has(test.result.error, "did not start: start went wrong")) << test.result.error;
    }
    {
        Recording test;
        test.folder.write("stop.fail", "");
        test.start();
        ASSERT_TRUE(test.waitFor("recording"));
        test.recorder.finish();
        ASSERT_TRUE(test.waitFor("done"));
        EXPECT_TRUE(has(test.result.error, "no recording: stop went wrong")) << test.result.error;
    }
    {
        Recording test;
        test.folder.write("convert.fail", "");
        test.start();
        ASSERT_TRUE(test.waitFor("recording"));
        test.recorder.finish();
        ASSERT_TRUE(test.waitFor("done"));
        EXPECT_TRUE(has(test.result.error, "convert went wrong")) << test.result.error;
        EXPECT_TRUE(test.result.file.empty());
        EXPECT_TRUE(std::filesystem::exists(test.job.raw)) << "kept, to look at";
    }
    {
        Recording test;
        test.job.collector = test.folder.path() / "none.exe";
        test.start();
        ASSERT_TRUE(test.waitFor("done"));
        EXPECT_TRUE(has(test.result.error, "did not start")) << test.result.error;
    }
}

TEST(ProfileRecorder, AbandonedItEndsAtOnceAndSaysNothingMore) {
    const auto abandon = [](Recording& test) {
        const auto from = std::chrono::steady_clock::now();
        test.recorder.abandon();
        return std::chrono::steady_clock::now() - from;
    };
    {
        Recording test;   // while recording: the collector's session ends with this process
        test.start();
        ASSERT_TRUE(test.waitFor("recording"));
        EXPECT_LT(abandon(test), 1s);
        EXPECT_EQ(test.commands(), "start update ");
        EXPECT_EQ(test.said(), "recording ");
    }
    {
        Recording test;   // it wouldn't: stopped here
        test.folder.write("update.fail", "");
        test.start();
        ASSERT_TRUE(test.waitFor("recording"));
        abandon(test);
        EXPECT_EQ(test.commands(), "start update stop ");
        EXPECT_EQ(test.said(), "recording ");
    }
    {
        Recording test;   // while the session starts: never left half started
        test.folder.write("start.slow", "");
        test.start();
        ASSERT_TRUE(test.waitForCall("start "));
        EXPECT_LT(abandon(test), 5s);
        EXPECT_EQ(test.commands(), "start update ");
        EXPECT_EQ(test.said(), "");
    }
    {
        Recording test;   // while the file is made
        test.folder.write("convert.hang", "");
        test.start();
        ASSERT_TRUE(test.waitFor("recording"));
        test.recorder.finish();
        ASSERT_TRUE(test.waitForCall("start update stop convert "));
        EXPECT_LT(abandon(test), 2s);
        EXPECT_EQ(test.said(), "recording stopping ");
    }
    Recording never;
    never.recorder.abandon();
}

TEST(ProfileRecorder, ARealRecordingOfASuspendedProgram) {
    const std::filesystem::path collector = build::findVisualStudio() / "Team Tools" / "DiagnosticsHub" / "Collector" / "VSDiagnostics.exe";
    if (!std::filesystem::exists(collector)) {
        GTEST_SKIP() << "no VSDiagnostics.exe";
    }
    build::Process load;
    build::ProcessOptions options;
    options.args = {PROFILE_LOAD_EXE};
    options.lowPriority = false;
    options.suspended = true;
    std::string error;
    ASSERT_TRUE(load.start(options, [](const std::string&) {}, nullptr, error)) << error;
    Recording test;
    test.job.collector = collector;
    test.job.converter = PROFILE_TOOL_EXE;
    test.job.pid = load.pid();
    test.job.symbols = std::filesystem::path(PROFILE_LOAD_EXE).parent_path();
    test.start();
    ASSERT_TRUE(test.waitFor("recording")) << test.result.error;
    ASSERT_TRUE(load.resume());
    std::this_thread::sleep_for(2s);
    load.kill();   // recorded to its end
    load.wait();
    test.recorder.finish();
    ASSERT_TRUE(test.waitFor("done"));
    ASSERT_EQ(test.result.error, "");
    const auto reportOf = [&](const std::filesystem::path& file) {
        build::ProcessOptions report;
        report.args = {PROFILE_TOOL_EXE, "report", file.u8string(), "--top", "20"};
        if (file == test.job.raw) {   // the other is of one program
            report.args.insert(report.args.end(), {"--pid", std::to_string(test.job.pid)});
        }
        std::vector<std::string> lines;
        EXPECT_EQ(build::runAndCapture(report, lines, error), 0) << error;
        std::string all;
        for (const std::string& line : lines) {
            all += line + "\n";
        }
        return all;
    };
    std::string table = reportOf(test.job.file);
    EXPECT_TRUE(has(table, "profile_load.exe!threeParts")) << table;
    // Without a repository, the program's own sources are kept beside it.
    const std::filesystem::path sources = ProfileStore::sourcesOf(test.job.file);
    ASSERT_TRUE(std::filesystem::exists(sources));
    EXPECT_FALSE(std::filesystem::is_empty(sources));
    std::filesystem::remove_all(sources);
    EXPECT_FALSE(test.workLeft());

    // The same as the raw recording says.
    const std::string raw = reportOf(test.job.raw);
    const std::string note = "Note: a note\n";   // kept in the file only
    ASSERT_TRUE(has(table, note)) << table;
    table.erase(table.find(note), note.size());
    EXPECT_EQ(table, raw);
}

TEST(ProfileStore, KeepsTheNewestAndWhatIsntItsOwn) {
    const TempFolder folder("profile_store");
    const ProfileStore store(folder.path());
    const auto at = std::chrono::system_clock::now();
    const std::filesystem::path first = store.newFile("C:\\x\\tiny.exe", at);
    EXPECT_TRUE(has(first.filename().string(), " tiny.ctprofile")) << first;
    std::ofstream(first) << "x";
    const std::filesystem::path second = store.newFile("C:\\x\\tiny.exe", at);
    EXPECT_TRUE(has(second.filename().string(), " tiny (2).ctprofile")) << second;
    std::filesystem::remove(first);

    for (int i = 10; i < 35; ++i) {
        folder.write("2026-01-01 10-00-" + std::to_string(i) + " a.ctprofile", "x");
    }
    folder.write("before the fix.ctprofile", "x");
    folder.write("latest.diagsession", "x");
    folder.write("recording-old/a", "x");
    folder.write("2026-01-01 10-00-34 a.sources/12", "x");   // its profile stays
    folder.write("2026-01-01 10-00-12 a.sources/12", "x");   // goes now
    folder.write("2025-01-01 10-00-12 b.sources/12", "x");   // was deleted by hand
    folder.write("mine.sources/12", "x");
    folder.write("recording-new/a", "x");
    std::filesystem::last_write_time(folder.path() / "recording-old", std::filesystem::file_time_type::clock::now() - 48h);
    store.tidy();
    const std::vector<std::filesystem::path> files = store.files();
    ASSERT_EQ(files.size(), ProfileStore::kKept);
    EXPECT_EQ(files.front().filename(), "2026-01-01 10-00-34 a.ctprofile");
    EXPECT_EQ(files.back().filename(), "2026-01-01 10-00-15 a.ctprofile");
    EXPECT_TRUE(std::filesystem::exists(folder.path() / "before the fix.ctprofile"));
    EXPECT_TRUE(std::filesystem::exists(folder.path() / "latest.diagsession"));
    EXPECT_FALSE(std::filesystem::exists(folder.path() / "recording-old"));
    EXPECT_TRUE(std::filesystem::exists(folder.path() / "recording-new"));
    EXPECT_TRUE(std::filesystem::exists(ProfileStore::sourcesOf(files.front())));
    EXPECT_FALSE(std::filesystem::exists(folder.path() / "2026-01-01 10-00-12 a.sources"));
    EXPECT_FALSE(std::filesystem::exists(folder.path() / "2025-01-01 10-00-12 b.sources"));
    EXPECT_TRUE(std::filesystem::exists(folder.path() / "mine.sources"));

    const ProfileStore none(folder.path() / "not there");
    none.tidy();
    EXPECT_TRUE(none.files().empty());
}
