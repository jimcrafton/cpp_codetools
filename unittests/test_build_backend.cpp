// B-0: the backend seam. detectBackend, and BuildSession driven end to end by a fake backend (a command printing a fake
// compiler error): the session streams it, reads it with the backend's parser, reports status, and cancel works.
#include <build/backend.h>
#include <build/cmakebackend.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>

namespace fs = std::filesystem;
using namespace build;

namespace {

class TempFolder {
public:
    TempFolder() {
        std::random_device rd;
        path_ = fs::temp_directory_path() / ("cppbuild_backend_test_" + std::to_string(rd()));
        fs::create_directories(path_);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    const fs::path& path() const { return path_; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(path_ / name, std::ios::binary) << text; }

private:
    fs::path path_;
};

// "FAKE-ERROR file:line: message"; file relative to the folder.
class FakeParser : public OutputParser {
public:
    explicit FakeParser(fs::path folder) : folder_(std::move(folder)) {}

    std::vector<Diagnostic> feed(const std::string& line) override {
        static const std::string kPrefix = "FAKE-ERROR ";
        if (line.rfind(kPrefix, 0) != 0) {
            return {};
        }
        const std::size_t colon = line.find(':', kPrefix.size());
        const std::size_t second = line.find(':', colon + 1);
        Diagnostic d;
        d.file = (folder_ / line.substr(kPrefix.size(), colon - kPrefix.size())).lexically_normal();
        d.line = static_cast<std::uint32_t>(std::stoul(line.substr(colon + 1, second - colon - 1)));
        d.message = line.substr(second + 2);
        d.tool = "fake";
        return {d};
    }
    std::vector<Diagnostic> finish() override { return {}; }

private:
    fs::path folder_;
};

class FakeBackend : public Backend {
public:
    explicit FakeBackend(fs::path folder) : folder_(std::move(folder)) {}

    std::string kind() const override { return "fake"; }
    fs::path folder() const override { return folder_; }
    void reload() override { ++version_; }
    std::vector<Choice> choices() const override { return {{"only", "Only profile"}}; }
    fs::path buildDir(const std::string&) const override { return folder_ / "out"; }
    void watch(const std::string&) override {}
    void refreshTargets() override {}
    void readTargetsNow(const std::string&) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (targets_.empty()) {
            targets_.push_back({"app", "executable", "application", (folder_ / "app.exe").u8string()});
            ++version_;
        }
    }
    std::vector<TargetInfo> targets() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return targets_;
    }
    fs::path outputOf(const std::string&, const std::string& target) const override {
        return target == "app" ? folder_ / "app.exe" : fs::path();
    }
    std::uint64_t version() const override { return version_.load(); }
    bool prepare(const std::string&, Environment& env, const std::function<void(const std::string&)>& say, std::string& error) override {
        if (refusePrepare) {
            error = "the fake toolchain is missing";
            return false;
        }
        say("preparing the fake toolchain");
        env = currentEnvironment();
        env["FAKE_BACKEND"] = "yes";
        return true;
    }
    bool needsConfigure(const std::string&) const override { return !configured_.load(); }
    std::vector<std::string> configureCommand(const std::string&) override {
        ++configures;
        configured_ = true;
        return {"cmd.exe", "/d", "/c", "echo configured"};
    }
    bool buildSteps(const std::string&, Action action, const std::string& target, std::vector<BuildStep>& steps, std::string&) override {
        BuildStep step;
        if (action == Action::Rebuild) {
            step.command = {"cmd.exe", "/d", "/c", "echo waiting& ping -n 60 127.0.0.1 >nul"};
        } else {
            step.command = {"cmd.exe", "/d", "/c", "echo env=%FAKE_BACKEND% target=" + target + "& echo FAKE-ERROR src\\shape.bob:7: no such selector& exit /b 1"};
        }
        steps.push_back(std::move(step));
        return true;
    }
    std::unique_ptr<OutputParser> parser(const std::string&) const override { return std::make_unique<FakeParser>(folder_); }

    std::atomic<int> configures{0};
    std::atomic<bool> refusePrepare{false};

private:
    const fs::path folder_;
    mutable std::mutex mutex_;
    std::vector<TargetInfo> targets_;
    std::atomic<bool> configured_{false};
    std::atomic<std::uint64_t> version_{1};
};

std::string allOutput(const BuildSession& session, std::size_t from = 0) {
    std::size_t next = 0;
    std::string all;
    for (const std::string& l : session.output(from, next)) {
        all += l + "\n";
    }
    return all;
}

} // namespace

TEST(BuildBackend, DetectFindsCMakeAndNothingElseYet) {
    TempFolder empty;
    EXPECT_EQ(detectBackend(empty.path()), nullptr);
    EXPECT_EQ(detectBackend(fs::path()), nullptr);

    TempFolder lists;
    lists.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(p NONE)\n");
    const std::shared_ptr<Backend> cmake = detectBackend(lists.path());
    ASSERT_NE(cmake, nullptr);
    EXPECT_EQ(cmake->kind(), "cmake");
    EXPECT_EQ(cmake->folder(), lists.path());
    ASSERT_FALSE(cmake->choices().empty());   // the built-in default-debug / default-release
    EXPECT_EQ(cmake->choices().front().id, "default-debug");
    EXPECT_TRUE(cmake->needsConfigure("default-debug"));   // not configured yet

    TempFolder presetsOnly;
    presetsOnly.write("CMakePresets.json", R"({"version": 3, "configurePresets": [{"name": "p", "generator": "Ninja", "binaryDir": "${sourceDir}/out"}]})");
    const std::shared_ptr<Backend> fromPresets = detectBackend(presetsOnly.path());
    ASSERT_NE(fromPresets, nullptr);
    EXPECT_EQ(fromPresets->kind(), "cmake");
    EXPECT_EQ(fromPresets->buildDir("p"), presetsOnly.path() / "out");
}

TEST(BuildBackend, TheSessionKeepsItsBackendForTheSameFolderAndHasNothingToBuildWithoutOne) {
    TempFolder empty;
    BuildSession session;
    session.setFolder(empty.path());
    EXPECT_EQ(session.backend(), nullptr);
    EXPECT_EQ(session.cmakeBackend(), nullptr);
    EXPECT_TRUE(session.choices().empty());
    std::string error;
    EXPECT_FALSE(session.start(Action::Build, "", error));
    EXPECT_NE(error.find("nothing to build"), std::string::npos) << error;

    TempFolder lists;
    lists.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(p NONE)\n");
    std::uint64_t version = session.version();
    session.setFolder(lists.path());
    EXPECT_GT(session.version(), version);
    const std::shared_ptr<Backend> first = session.backend();
    ASSERT_NE(session.cmakeBackend(), nullptr);
    EXPECT_EQ(session.selected(), "default-debug");
    version = session.version();
    session.setFolder(lists.path());   // read again: the same backend
    EXPECT_EQ(session.backend(), first);
    EXPECT_GT(session.version(), version);

    // Another backend for the same folder: version() still only goes up.
    version = session.version();
    session.setFolder(lists.path(), std::make_shared<FakeBackend>(lists.path()));
    EXPECT_GT(session.version(), version);
    EXPECT_EQ(session.cmakeBackend(), nullptr);
    EXPECT_EQ(session.model(), nullptr);
    EXPECT_EQ(session.selected(), "only");
}

TEST(BuildBackend, AFakeBackendsBuildIsStreamedReadWithItsParserAndReported) {
    TempFolder dir;
    const auto fake = std::make_shared<FakeBackend>(dir.path());
    BuildSession session;
    session.setFolder(dir.path(), fake);
    ASSERT_EQ(session.selected(), "only");
    EXPECT_EQ(session.binaryDir(), dir.path() / "out");
    EXPECT_TRUE(session.targets().empty());
    const std::uint64_t before = session.version();

    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "app", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(30)));
    const std::string all = allOutput(session);
    EXPECT_NE(all.find("== Build Only profile =="), std::string::npos) << all;
    EXPECT_NE(all.find("preparing the fake toolchain\n"), std::string::npos) << all;
    EXPECT_NE(all.find("\nconfigured\n"), std::string::npos) << all;   // it needed configuring first
    EXPECT_NE(all.find("env=yes target=app\n"), std::string::npos) << all;   // in the environment prepare gave
    EXPECT_NE(all.find("FAKE-ERROR src\\shape.bob:7: no such selector"), std::string::npos) << all;

    const std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_EQ(problems.size(), 1u) << all;
    EXPECT_EQ(problems[0].tool, "fake");
    EXPECT_EQ(problems[0].file, (dir.path() / "src" / "shape.bob").lexically_normal());
    EXPECT_EQ(problems[0].line, 7u);
    EXPECT_EQ(problems[0].message, "no such selector");
    const Status status = session.status();
    EXPECT_FALSE(status.succeeded);
    EXPECT_FALSE(status.cancelled);
    EXPECT_EQ(status.exitCode, 1);
    EXPECT_EQ(status.errors, 1u);
    EXPECT_EQ(status.target, "app");
    EXPECT_EQ(status.summary.rfind("Build failed: 1 error (", 0), 0u) << status.summary;

    // The targets the run left, and where Run finds their output.
    ASSERT_EQ(session.targets().size(), 1u);
    EXPECT_EQ(session.targets()[0].name, "app");
    EXPECT_EQ(session.outputOf("app"), dir.path() / "app.exe");
    EXPECT_TRUE(session.selectTarget("app"));
    EXPECT_FALSE(session.selectTarget("other"));
    EXPECT_GT(session.version(), before);

    // Configured now: the next build does not configure again.
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(30)));
    EXPECT_EQ(fake->configures.load(), 1);
    EXPECT_EQ(allOutput(session, session.status().firstLine).find("configured"), std::string::npos);
}

TEST(BuildBackend, CancelStopsAFakeBackendsRun) {
    TempFolder dir;
    const auto fake = std::make_shared<FakeBackend>(dir.path());
    BuildSession session;
    session.setFolder(dir.path(), fake);
    std::string error;
    ASSERT_TRUE(session.start(Action::Rebuild, "", error)) << error;
    for (int i = 0; i < 200 && allOutput(session).find("\nwaiting\n") == std::string::npos; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ASSERT_NE(allOutput(session).find("\nwaiting\n"), std::string::npos) << allOutput(session);
    EXPECT_TRUE(session.status().running);
    const auto t0 = std::chrono::steady_clock::now();
    session.cancel();
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(10)));
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(10));
    const Status status = session.status();
    EXPECT_TRUE(status.cancelled);
    EXPECT_FALSE(status.succeeded);
    EXPECT_EQ(status.summary, "Rebuild cancelled");
}

TEST(BuildBackend, APrepareThatFailsIsAProblemAndNothingRuns) {
    TempFolder dir;
    const auto fake = std::make_shared<FakeBackend>(dir.path());
    fake->refusePrepare = true;
    BuildSession session;
    session.setFolder(dir.path(), fake);
    std::string error;
    ASSERT_TRUE(session.start(Action::Build, "", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(30)));
    EXPECT_EQ(fake->configures.load(), 0);
    const std::vector<Diagnostic> problems = session.diagnostics();
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0].tool, "ide");
    EXPECT_EQ(problems[0].message, "the fake toolchain is missing");
    EXPECT_NE(allOutput(session).find("error: the fake toolchain is missing"), std::string::npos);
    EXPECT_FALSE(session.status().succeeded);
}
