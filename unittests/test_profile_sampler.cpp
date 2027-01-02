// The sampler, with real programs (fixtures/sampled_load) whose shares, stacks and threads are known. They keep up to every core busy for
// a second or two each.
#include <profile/pdbsymbols.h>
#include <profile/report.h>
#include <profile/sampler.h>

#include <build/process.h>

#include <gtest/gtest.h>

#include "tempfolder.h"

#include <windows.h>
#include <processsnapshot.h>

#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;

struct Recorded {
    profile::Trace trace;
    profile::Profile profile;
    profile::Sampler::Counts counts;
};

// How often the program's threads are suspended, all together.
unsigned long suspended(unsigned long pid) {
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    HPSS snapshot = nullptr;
    unsigned long all = 0;
    if (::PssCaptureSnapshot(process, PSS_CAPTURE_THREADS, 0, &snapshot) == ERROR_SUCCESS) {
        HPSSWALK walk = nullptr;
        ::PssWalkMarkerCreate(nullptr, &walk);
        PSS_THREAD_ENTRY entry{};
        while (::PssWalkSnapshot(snapshot, PSS_WALK_THREADS, walk, &entry, sizeof(entry)) == ERROR_SUCCESS) {
            all += entry.SuspendCount;
        }
        ::PssWalkMarkerFree(walk);
        ::PssFreeSnapshot(::GetCurrentProcess(), snapshot);
    } else {
        all = ~0ul;
    }
    ::CloseHandle(process);
    return all;
}

// Started suspended and recorded from its first instruction on. `kill`: the program is killed then, not the recording stopped.
Recorded record(const std::string& exe, const std::vector<std::string>& arguments, std::chrono::milliseconds time, std::uint32_t rate = 1000,
                bool kill = false) {
    build::Process load;
    build::ProcessOptions options;
    options.args = {exe};
    options.args.insert(options.args.end(), arguments.begin(), arguments.end());
    options.lowPriority = false;
    options.suspended = true;
    std::string error;
    if (!load.start(options, [](const std::string&) {}, nullptr, error)) {
        throw std::runtime_error(error);
    }
    const unsigned long pid = load.pid();
    const HANDLE stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Recorded made;
    {
        profile::Sampler sampler(pid, rate);
        std::thread ending;
        sampler.run(stop, [&]() {
            EXPECT_TRUE(load.resume());
            ending = std::thread([&]() {
                std::this_thread::sleep_for(time);
                if (kill) {
                    load.kill();
                } else {
                    ::SetEvent(stop);
                }
            });
        });
        ending.join();
        if (load.running() && !kill && arguments.front() != "quick") {
            EXPECT_EQ(suspended(pid), 0u) << "every thread goes on";
        }
        made.counts = sampler.counts();
        made.trace = sampler.finish();
    }
    ::CloseHandle(stop);
    load.kill();
    load.wait();
    profile::PdbSymbols symbols({});
    made.profile = profile::makeProfile(made.trace, symbols, pid);
    EXPECT_TRUE(symbols.problems().empty());
    return made;
}

double share(const profile::Profile& profile, const std::string& function, bool inlined = false) {
    double all = 0;
    for (const profile::FunctionRow& row : profile::makeReport(profile, inlined)) {
        if (row.function != profile::Profile::kNone && profile.functions[row.function].name == function) {
            all += 100.0 * static_cast<double>(row.total) / static_cast<double>(profile.samples.size());
        }
    }
    return all;
}

void expectKnownShares(const profile::Profile& profile) {
    constexpr double kNear = 5;
    EXPECT_NEAR(share(profile, "burn30"), 30, kNear);
    EXPECT_NEAR(share(profile, "burn70"), 70, kNear);
    EXPECT_NEAR(share(profile, "inlinedPart", true), 10, kNear);
    EXPECT_NEAR(share(profile, "dllPart"), 15, kNear);
    EXPECT_NEAR(share(profile, "recursivePart"), 15, kNear);
    EXPECT_NEAR(share(profile, "templatePart<int>"), 10, kNear);
    EXPECT_NEAR(share(profile, "templatePart<double>"), 10, kNear);
}

std::string all(const profile::Profile& profile) {
    std::string text;
    for (const profile::FunctionRow& row : profile::makeReport(profile)) {
        text += std::to_string(row.own) + " " + std::to_string(row.total) + " " + profile.functions[row.function].name + "\n";
    }
    return text;
}

} // namespace

TEST(ProfileSampler, TheKnownSharesWithAndWithoutOptimization) {
    for (const char* exe : {SAMPLED_OPTIMIZED_EXE, SAMPLED_PLAIN_EXE}) {
        SCOPED_TRACE(exe);
        const Recorded made = record(exe, {"shares"}, 3s);
        expectKnownShares(made.profile);
        EXPECT_GT(share(made.profile, "main"), 97) << all(made.profile);
        EXPECT_GT(share(made.profile, "mainCRTStartup"), 97);
        EXPECT_EQ(made.counts.cut, 0u);
        EXPECT_LT(made.counts.notCaught, 30);
        EXPECT_EQ(made.counts.samples, made.profile.samples.size());
        EXPECT_NEAR(static_cast<double>(made.counts.samples), 3000, 300) << "one busy thread";
        EXPECT_NEAR(static_cast<double>(profile::lengthOf(made.profile)) / 1e9, 3, 0.3);
        EXPECT_EQ(made.trace.sampleNs, 1000000u);
        EXPECT_GT(made.profile.about.startedAt, 1700000000u);
        EXPECT_NE(std::string(exe).find(made.profile.about.program), std::string::npos) << made.profile.about.program;
        EXPECT_GT(made.profile.about.program.size(), 4u);
    }
}

TEST(ProfileSampler, StacksOfKnownDepth) {
    for (const char* exe : {SAMPLED_OPTIMIZED_EXE, SAMPLED_PLAIN_EXE}) {
        SCOPED_TRACE(exe);
        const Recorded made = record(exe, {"deep", "500"}, 500ms);
        ASSERT_GT(made.profile.samples.size(), 300u);
        std::size_t right = 0;
        for (const profile::Profile::Sample& sample : made.profile.samples) {
            std::size_t downs = 0;
            std::string outer;
            for (std::uint32_t node = sample.node; node != profile::Profile::kNone; node = made.profile.nodes[node].caller) {
                const profile::Profile::Function& function = made.profile.functions[made.profile.frames[made.profile.nodes[node].frame].function];
                downs += function.name == "down" ? 1 : 0;
                outer = made.profile.modules[function.module];
            }
            right += downs == 501 && outer == "ntdll.dll" ? 1 : 0;
        }
        EXPECT_GT(static_cast<double>(right), 0.95 * static_cast<double>(made.profile.samples.size()));
        EXPECT_EQ(made.counts.cut, 0u);
    }
    const Recorded tooDeep = record(SAMPLED_OPTIMIZED_EXE, {"deep", "3000"}, 300ms);
    EXPECT_GT(static_cast<double>(tooDeep.counts.cut), 0.9 * static_cast<double>(tooDeep.counts.samples));
    EXPECT_GT(share(tooDeep.profile, "down"), 90);
}

TEST(ProfileSampler, MoreBusyThreadsThanCoresAndWaitingOnes) {
    const unsigned busy = std::thread::hardware_concurrency() * 3 / 2;
    const Recorded made = record(SAMPLED_OPTIMIZED_EXE, {"crowd", std::to_string(busy), "20"}, 2s);
    expectKnownShares(made.profile);
    std::map<std::uint32_t, std::size_t> threads;
    for (const profile::Sample& sample : made.trace.samples) {
        ++threads[sample.tid];
    }
    std::size_t often = 0;
    for (const auto& [tid, count] : threads) {
        often += count > 50 ? 1 : 0;
    }
    EXPECT_LE(often, busy) << "those that wait are left alone";
    EXPECT_GE(often, busy * 3 / 4) << "Windows doesn't share the cores evenly";
    EXPECT_GT(made.counts.ticks, 1000u) << "a thread that waits for a core holds nothing up";
    EXPECT_LT(made.counts.notCaught, 0.02 * static_cast<double>(made.counts.samples));
    EXPECT_EQ(made.counts.cut, 0u);
}

TEST(ProfileSampler, ThreadsThatLiveForAMomentAreCounted) {
    const Recorded made = record(SAMPLED_OPTIMIZED_EXE, {"churn"}, 2s);
    EXPECT_GT(made.counts.samples, 500u);
    EXPECT_LT(made.counts.notCaught, 0.05 * static_cast<double>(made.counts.samples));
    std::set<std::uint32_t> threads;
    for (const profile::Sample& sample : made.trace.samples) {
        threads.insert(sample.tid);
    }
    EXPECT_GT(threads.size(), 100u);
}

TEST(ProfileSampler, CodeMadeWhileTheProgramRuns) {
    const Recorded made = record(SAMPLED_OPTIMIZED_EXE, {"made"}, 500ms);
    EXPECT_GT(share(made.profile, "spinning"), 90) << all(made.profile);
    EXPECT_GT(share(made.profile, "main"), 90) << "through its frame pointer";
    EXPECT_LT(static_cast<double>(made.counts.cut), 0.02 * static_cast<double>(made.counts.samples));
}

TEST(ProfileSampler, AProgramThatEndsOrIsEndedMeanwhile) {
    const Recorded quick = record(SAMPLED_OPTIMIZED_EXE, {"quick"}, 1s);
    EXPECT_GT(quick.counts.samples, 5u);
    EXPECT_GT(share(quick.profile, "main"), 50) << all(quick.profile);
    for (int i = 0; i < 5; ++i) {
        const Recorded killed = record(SAMPLED_OPTIMIZED_EXE, {"crowd", "8", "0"}, std::chrono::milliseconds(150 + i), 1000, true);
        EXPECT_GT(killed.counts.samples, 100u);
    }
}

TEST(ProfileSampler, TheRate) {
    const Recorded made = record(SAMPLED_OPTIMIZED_EXE, {"shares"}, 1s, 250);
    EXPECT_NEAR(static_cast<double>(made.counts.samples), 250, 40);
    EXPECT_EQ(made.trace.sampleNs, 4000000u);
}

TEST(ProfileSampler, SaysWhatItCantRecord) {
    const auto messageOf = [](std::uint32_t pid, std::uint32_t rate) -> std::string {
        try {
            profile::Sampler sampler(pid, rate);
        } catch (const std::runtime_error& e) {
            return e.what();
        }
        return "recorded";
    };
    EXPECT_NE(messageOf(::GetCurrentProcessId(), 1000).find("itself"), std::string::npos);
    EXPECT_NE(messageOf(0xFFFFFFF0, 1000).find("no such program"), std::string::npos);
    EXPECT_NE(messageOf(4, 1000).find("doesn't let"), std::string::npos) << messageOf(4, 1000);
    EXPECT_NE(messageOf(::GetCurrentProcessId() ^ 4, 0).find("rate"), std::string::npos);
    build::Process old;   // 32-bit
    build::ProcessOptions options;
    options.args = {"C:\\Windows\\SysWOW64\\cmd.exe", "/k"};
    options.input = true;
    std::string error;
    if (old.start(options, [](const std::string&) {}, nullptr, error)) {
        EXPECT_NE(messageOf(old.pid(), 1000).find("32-bit"), std::string::npos);
    }
}
