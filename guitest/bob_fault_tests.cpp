// Faults on purpose in bob's front end (docs/ide-bob-plan.md, "Crash containment as built"): build::BobAnalysis has to
// outlive them. A process of its own, since each test leaves a thread or a workspace behind; no window, no input.
// Debug builds with bob only: the "# bob-test-fault:" hook isn't in a release.
#include "build/bobserve.h"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <windows.h>

namespace fs = std::filesystem;
using namespace build;

#ifdef CPPCODETOOLS_BOB_FAULT_HOOKS

namespace {

constexpr const char* kGood = "program good, 1.0.0\n{\n    msg main: (args: array) -> int32 { return nope; }\n}\n";

std::string faulty(const std::string& kind) {
    return "program bad, 1.0.0\n# bob-test-fault: " + kind + "\n{\n    msg main: (args: array) -> int32 { return 0; }\n}\n";
}

// What the front end's threads hand over.
template <typename T>
class Inbox {
public:
    void put(T value) {
        std::lock_guard lock(mutex_);
        items_.push_back(std::move(value));
        ready_.notify_all();
    }
    bool waitFor(std::size_t count, std::chrono::seconds limit = std::chrono::seconds(30)) {
        std::unique_lock lock(mutex_);
        return ready_.wait_for(lock, limit, [&] { return items_.size() >= count; });
    }
    std::vector<T> items() {
        std::lock_guard lock(mutex_);
        return items_;
    }

private:
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<T> items_;
};

class BobFaults : public ::testing::Test {
protected:
    void SetUp() override {
        BobAnalysis::setTestFaults(true);
        folder_ = fs::temp_directory_path() / ("bob_faults_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()));
    }
    void TearDown() override {
        std::error_code ignored;
        fs::remove_all(folder_, ignored);
    }

    BobContainment containment(std::chrono::milliseconds limit = std::chrono::seconds(30)) {
        BobContainment out;
        out.dumpFolder = folder_;
        out.timeLimit = limit;
        out.onFault = [this](const BobFault& fault) { faults_.put(fault); };
        return out;
    }

    // Whether `bob` finds good.bob's one error.
    static void expectAnswers(BobFrontEnd& bob) {
        Inbox<std::pair<bool, BobDiagnostics>> found;
        bob.open("good.bob", kGood, 100);
        bob.diagnostics("good.bob", [&](bool ok, const BobDiagnostics& d) { found.put({ok, d}); });
        ASSERT_TRUE(found.waitFor(1));
        EXPECT_TRUE(found.items()[0].first);
        EXPECT_EQ(found.items()[0].second.version, 100);
        EXPECT_FALSE(found.items()[0].second.problems.empty());
    }

    // A document that ends the front end: every waiting request is answered, the fault names the document, stop() returns
    // at once and a fresh front end works.
    void expectContained(const std::string& kind, BobFault::Kind expected, std::chrono::milliseconds limit) {
        Inbox<bool> answers;
        BobAnalysis bob;
        std::string error;
        ASSERT_TRUE(bob.start({}, nullptr, containment(limit), error)) << error;
        bob.open("good.bob", kGood, 1);
        bob.open("bad.bob", faulty(kind), 2);
        bob.hover("bad.bob", 4, 10, [&](bool ok, const std::optional<BobHover>&) { answers.put(ok); });
        bob.outline("good.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { answers.put(ok); });
        ASSERT_TRUE(faults_.waitFor(1));
        const BobFault fault = faults_.items()[0];
        EXPECT_EQ(fault.kind, expected) << fault.what;
        EXPECT_TRUE(fault.ended());
        EXPECT_EQ(fault.path, "bad.bob");
        EXPECT_EQ(fault.version, 2);
        EXPECT_EQ(fault.request, "hover");
        ASSERT_TRUE(answers.waitFor(2));
        EXPECT_EQ(answers.items(), (std::vector<bool>{false, false}));

        // Asked after it: answered at once.
        bool asked = false;
        bob.outline("good.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { asked = !ok; });
        EXPECT_TRUE(asked);
        EXPECT_TRUE(bob.running());
        const auto stopping = std::chrono::steady_clock::now();
        bob.stop();
        EXPECT_LT(std::chrono::steady_clock::now() - stopping, std::chrono::seconds(1));
        EXPECT_FALSE(bob.running());

        ASSERT_TRUE(bob.start({}, nullptr, containment(), error)) << error;
        expectAnswers(bob);
        bob.stop();
        EXPECT_EQ(faults_.items().size(), 1u);
    }

    void expectDump(const std::string& what) {
        const BobFault fault = faults_.items().at(0);
        EXPECT_NE(fault.what.find(what), std::string::npos) << fault.what;
        ASSERT_FALSE(fault.dump.empty());
        char head[4] = {};
        std::ifstream(fault.dump, std::ios::binary).read(head, 4);
        EXPECT_EQ(std::string(head, 4), "MDMP");
        std::stringstream text;
        text << std::ifstream(fs::path(fault.dump).replace_extension(".txt")).rdbuf();
        for (const std::string& part : {std::string("request:   hover"), std::string("bad.bob (version 2)"), what, BobAnalysis::frontEndId()}) {
            EXPECT_NE(text.str().find(part), std::string::npos) << part << " in\n" << text.str();
        }
    }

    fs::path folder_;
    Inbox<BobFault> faults_;
};

} // namespace

TEST_F(BobFaults, AnInternalErrorIsReportedAndTheOthersAreAnswered) {
    BobAnalysis bob;
    std::string error;
    ASSERT_TRUE(bob.start({}, nullptr, containment(), error)) << error;
    bob.open("bad.bob", faulty("internal"), 2);
    Inbox<bool> answers;
    bob.outline("bad.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { answers.put(ok); });
    ASSERT_TRUE(answers.waitFor(1));
    EXPECT_FALSE(answers.items()[0]);
    ASSERT_TRUE(faults_.waitFor(1));
    EXPECT_EQ(faults_.items()[0].kind, BobFault::Kind::InternalError);
    EXPECT_FALSE(faults_.items()[0].ended());
    EXPECT_EQ(faults_.items()[0].path, "bad.bob");
    EXPECT_EQ(faults_.items()[0].version, 2);
    expectAnswers(bob);   // the same front end
}

TEST_F(BobFaults, AnAccessViolationLeavesADumpAndTheProcessAlive) {
    expectContained("null", BobFault::Kind::Crash, std::chrono::seconds(30));
    expectDump("access violation writing 0x0");
}

TEST_F(BobFaults, AStackOverflowLeavesADumpAndTheProcessAlive) {
    expectContained("stack", BobFault::Kind::Crash, std::chrono::seconds(30));
    expectDump("stack overflow");
}

TEST_F(BobFaults, AnEndlessLoopIsLeftBehindAtTheLimit) {
    expectContained("loop", BobFault::Kind::TimeLimit, std::chrono::milliseconds(700));
    EXPECT_TRUE(faults_.items().at(0).dump.empty());
}

TEST_F(BobFaults, AFaultInABackgroundCheckNamesItsDocument) {
    Inbox<BobDiagnostics> checked;
    BobAnalysis bob;
    std::string error;
    ASSERT_TRUE(bob.start({}, [&](const BobDiagnostics& d) { checked.put(d); }, containment(), error)) << error;
    bob.open("good.bob", kGood, 1);
    ASSERT_TRUE(checked.waitFor(1));
    bob.open("C:/Dir/bad.bob", faulty("null"), 9);
    ASSERT_TRUE(faults_.waitFor(1));
    EXPECT_EQ(faults_.items()[0].request, "diagnostics");
    EXPECT_EQ(faults_.items()[0].path, "C:/Dir/bad.bob");
    EXPECT_EQ(faults_.items()[0].version, 9);
}

TEST_F(BobFaults, AFaultOfOneFrontEndLeavesAnotherAlone) {
    BobAnalysis shared;
    BobAnalysis own;   // a class edit's check
    std::string error;
    ASSERT_TRUE(shared.start({}, nullptr, containment(), error)) << error;
    ASSERT_TRUE(own.start({}, nullptr, containment(), error)) << error;
    own.open("bad.bob", faulty("stack"), 2);
    own.outline("bad.bob", [](bool, std::int64_t, const std::vector<BobOutlineItem>&) {});
    ASSERT_TRUE(faults_.waitFor(1));
    expectAnswers(shared);
}

// Where the IDE goes after a second crash: the same documents, asked the same way, in a process of bobc's.
TEST_F(BobFaults, TheSeparateProcessAnswersWhereThisOneCrashed) {
    fs::path bobc;
    for (const char* build : {"x64-release", "x64-debug"}) {
        const fs::path candidate = fs::path(BOB_TEST_ROOT) / "out" / "build" / build / "bin" / "bobc.exe";
        if (bobc.empty() && fs::exists(candidate)) {
            bobc = candidate;
        }
    }
    if (bobc.empty()) {
        GTEST_SKIP() << "no bobc under " << BOB_TEST_ROOT;
    }
    std::string error;
    for (std::size_t crash = 1; crash <= 2; ++crash) {
        const std::unique_ptr<BobFrontEnd> here = makeBobFrontEnd(false, bobc);
        ASSERT_TRUE(here->start({}, nullptr, containment(), error)) << error;
        here->open("bad.bob", faulty("null"), 2);
        here->outline("bad.bob", [](bool, std::int64_t, const std::vector<BobOutlineItem>&) {});
        ASSERT_TRUE(faults_.waitFor(crash));
    }
    const std::unique_ptr<BobFrontEnd> apart = makeBobFrontEnd(true, bobc);
    ASSERT_TRUE(apart->start({}, nullptr, containment(), error)) << error;
    apart->open("bad.bob", faulty("null"), 2);
    Inbox<bool> answers;
    apart->outline("bad.bob", [&](bool ok, std::int64_t, const std::vector<BobOutlineItem>&) { answers.put(ok); });
    ASSERT_TRUE(answers.waitFor(1));
    EXPECT_TRUE(answers.items()[0]) << "bobc has no test faults";
    expectAnswers(*apart);
    EXPECT_EQ(faults_.items().size(), 2u);
}

#else

TEST(BobFaults, NeedADebugBuildWithBob) {
    GTEST_SKIP() << "no fault hooks in this build";
}

#endif
