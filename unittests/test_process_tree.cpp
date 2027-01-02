// What a program uses that we didn't start (build/processtree.h): one we only have the pid of.

#include <build/processtree.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>

using namespace build;
using namespace std::chrono_literals;

namespace {

// Ended with all it started; not for ProcessTree, which sees only the pid.
class Target {
public:
    explicit Target(std::string line) {
        job_ = ::CreateJobObjectA(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        STARTUPINFOA start{};
        start.cb = sizeof(start);
        started_ = ::CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &start, &info_) != FALSE;
        if (started_) {
            ::AssignProcessToJobObject(job_, info_.hProcess);
            ::ResumeThread(info_.hThread);
        }
    }
    ~Target() {
        ::CloseHandle(job_);
        if (started_) {
            ::WaitForSingleObject(info_.hProcess, 5000);
            ::CloseHandle(info_.hProcess);
            ::CloseHandle(info_.hThread);
        }
    }
    bool started() const { return started_; }
    unsigned long pid() const { return info_.dwProcessId; }
    void kill() {
        ::TerminateProcess(info_.hProcess, 1);
        ::WaitForSingleObject(info_.hProcess, 5000);
    }

private:
    HANDLE job_ = nullptr;
    PROCESS_INFORMATION info_{};
    bool started_ = false;
};

const ProcessUsage::Entry* entryOf(const std::optional<ProcessUsage>& usage, const char* name) {
    if (usage) {
        for (const ProcessUsage::Entry& entry : usage->processes) {
            if (::_stricmp(entry.name.c_str(), name) == 0) {
                return &entry;
            }
        }
    }
    return nullptr;
}

std::optional<ProcessUsage> usageWith(ProcessTree& tree, const char* name) {
    const auto end = std::chrono::steady_clock::now() + 10s;
    while (std::chrono::steady_clock::now() < end) {
        std::optional<ProcessUsage> usage = tree.usage();
        if (entryOf(usage, name) != nullptr) {
            return usage;
        }
        std::this_thread::sleep_for(20ms);
    }
    return std::nullopt;
}

double threadSeconds() {
    FILETIME created{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    ::GetThreadTimes(::GetCurrentThread(), &created, &ended, &kernel, &user);
    const auto ticks = [](const FILETIME& time) { return time.dwLowDateTime + time.dwHighDateTime * 4294967296.0; };
    return (ticks(kernel) + ticks(user)) / 1e7;
}

} // namespace

TEST(ProcessTree, FindsTheProgramsChildrenAndNobodyElse) {
    Target target("cmd.exe /d /c \"ping -n 30 127.0.0.1 >nul\"");
    Target other("ping.exe -n 30 127.0.0.1");
    ASSERT_TRUE(target.started() && other.started());
    ProcessTree tree(target.pid());
    EXPECT_STREQ(tree.name().c_str(), "cmd.exe");
    EXPECT_TRUE(tree.running());
    const std::optional<ProcessUsage> usage = usageWith(tree, "ping.exe");
    ASSERT_TRUE(usage.has_value());
    std::uint64_t privateBytes = 0;
    for (const ProcessUsage::Entry& entry : usage->processes) {
        EXPECT_NE(entry.pid, other.pid());
        EXPECT_GT(entry.privateBytes, 0u) << entry.name;
        EXPECT_NE(entry.creationTime, 0u) << entry.name;
        privateBytes += entry.privateBytes;
    }
    EXPECT_EQ(usage->processes.front().pid, target.pid());
    EXPECT_EQ(usage->privateBytes, privateBytes);
}

TEST(ProcessTree, AProcessThatIsGoneHasNoUsage) {
    EXPECT_TRUE(ProcessTree(0).name().empty());
    Target target("ping.exe -n 30 127.0.0.1");
    ASSERT_TRUE(target.started());
    ProcessTree tree(target.pid());
    EXPECT_TRUE(tree.usage().has_value());
    target.kill();
    EXPECT_FALSE(tree.running());
    const auto end = std::chrono::steady_clock::now() + 10s;   // conhost.exe ends a moment later
    while (std::chrono::steady_clock::now() < end && tree.usage()) {
        std::this_thread::sleep_for(20ms);
    }
    EXPECT_FALSE(tree.usage().has_value());
}

TEST(ProcessTree, KeepsTheCpuTimeOfAChildThatHasEnded) {
    // An inner cmd counts for a while and ends; then ping runs.
    Target target("cmd.exe /d /c \"cmd /d /c for /l %i in (1,1,3000000) do @rem & ping -n 30 127.0.0.1 >nul\"");
    ASSERT_TRUE(target.started());
    ProcessTree tree(target.pid());
    std::chrono::nanoseconds last{0};
    std::optional<ProcessUsage> usage;
    const auto end = std::chrono::steady_clock::now() + 30s;
    while (std::chrono::steady_clock::now() < end && entryOf(usage, "ping.exe") == nullptr) {
        usage = tree.usage();
        ASSERT_TRUE(usage.has_value());
        EXPECT_GE(usage->cpuTime, last) << "it never goes back";
        last = usage->cpuTime;
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_NE(entryOf(usage, "ping.exe"), nullptr);
    std::chrono::nanoseconds running{0};
    for (const ProcessUsage::Entry& entry : usage->processes) {
        running += entry.cpuTime;
    }
    EXPECT_GT(usage->cpuTime - running, 50ms);
}

TEST(ProcessTree, IsWithinFivePercentOfAKnownLoadAndCountsItsObjects) {
    // usage_load holds 100 MB and keeps one core busy.
    Target target(std::string("\"") + USAGE_LOAD_EXE + "\"");
    ASSERT_TRUE(target.started());
    ProcessTree tree(target.pid());
    const auto end = std::chrono::steady_clock::now() + 20s;
    std::optional<ProcessUsage> usage = tree.usage();
    while (std::chrono::steady_clock::now() < end && usage && usage->privateBytes < (std::uint64_t{100} << 20)) {
        std::this_thread::sleep_for(20ms);
        usage = tree.usage();
    }
    ASSERT_TRUE(usage.has_value());
    double cores = 0.0;
    for (int attempt = 0; attempt < 5 && (cores < 0.95 || cores > 1.05); ++attempt) {   // other programs can take the core for a while
        const std::optional<ProcessUsage> before = tree.usage();
        const auto from = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(1s);
        const std::optional<ProcessUsage> after = tree.usage();
        const auto to = std::chrono::steady_clock::now();
        ASSERT_TRUE(before && after);
        cores = std::chrono::duration<double>(after->cpuTime - before->cpuTime).count() / std::chrono::duration<double>(to - from).count();
        EXPECT_NEAR(static_cast<double>(after->privateBytes) / (1 << 20), 100.0, 10.0);   // conhost too
        usage = after;
    }
    EXPECT_NEAR(cores, 1.0, 0.05);

    ProcessCounter counter;
    const ProcessCounts counts = counter.count(*usage);
    EXPECT_GE(counts.threads, usage->processes.size());
    DWORD own = 0;
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, target.pid());
    ::GetProcessHandleCount(process, &own);
    ::CloseHandle(process);
    EXPECT_GT(own, 0u);
    EXPECT_GE(counts.handles, own);
    EXPECT_LT(counts.handles, 5000u);
}

TEST(ProcessCounter, SeesGdiAndUserObjects) {
    ProcessUsage usage;
    usage.processes.resize(1);
    usage.processes[0].pid = ::GetCurrentProcessId();
    FILETIME created{};
    FILETIME other{};
    ::GetProcessTimes(::GetCurrentProcess(), &created, &other, &other, &other);
    usage.processes[0].creationTime = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    ProcessCounter counter;
    const ProcessCounts before = counter.count(usage);
    HBRUSH brushes[20] = {};
    for (HBRUSH& brush : brushes) {
        brush = ::CreateSolidBrush(0x123456);
    }
    HMENU menu = ::CreateMenu();
    const ProcessCounts after = counter.count(usage);
    EXPECT_GE(after.gdiObjects, 20u);
    EXPECT_GT(after.gdiObjects, before.gdiObjects);   // not by 20: Windows keeps some deleted brushes for a while
    EXPECT_GE(after.userObjects, before.userObjects + 1);
    for (HBRUSH brush : brushes) {
        ::DeleteObject(brush);
    }
    ::DestroyMenu(menu);
    usage.processes[0].creationTime += 1;   // another process now
    EXPECT_EQ(counter.count(usage).handles, 0u);
}

TEST(ProcessTree, ReadingFourTimesASecondCostsUnderHalfAPercentOfACore) {
    Target target("cmd.exe /d /c \"ping -n 60 127.0.0.1 >nul\"");
    ASSERT_TRUE(target.started());
    ProcessTree tree(target.pid());
    ASSERT_TRUE(usageWith(tree, "ping.exe").has_value());
    const int readings = 2000;   // many: thread times go in steps of 16 ms
    double before = threadSeconds();
    for (int i = 0; i < readings; ++i) {
        ASSERT_TRUE(tree.usage().has_value());
    }
    const double reading = (threadSeconds() - before) / readings;
    const int looks = 100;
    before = threadSeconds();
    for (int i = 0; i < looks; ++i) {
        ProcessTree again(target.pid());   // opens it and looks once
    }
    const double look = (threadSeconds() - before) / looks;
    const double cores = reading * 4.0 + look / std::chrono::duration<double>(ProcessTree::kLookInterval).count();
    std::printf("a reading: %.0f us, a look for children: %.0f us; four a second and one in two: %.3f %% of a core\n", reading * 1e6, look * 1e6, cores * 100.0);
    EXPECT_LT(cores, 0.005);
}
