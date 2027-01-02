#include <profile/sampler.h>

#include "stackwalk.h"

#include <processsnapshot.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace profile {

namespace {

struct CloseIt {
    using pointer = HANDLE;
    void operator()(HANDLE handle) const { ::CloseHandle(handle); }
};
using Handle = std::unique_ptr<std::remove_pointer_t<HANDLE>, CloseIt>;

struct FreePages {
    void operator()(std::byte* pages) const { ::VirtualFree(pages, 0, MEM_RELEASE); }
};
using Pages = std::unique_ptr<std::byte, FreePages>;

constexpr std::size_t kMostStack = std::size_t{1} << 20;      // copied of one: the whole stack of a usual thread
constexpr std::size_t kMostHelpers = 64;
constexpr std::size_t kMostSamples = 30000000;                // about 1 GB
constexpr double kListSeconds = 0.05;
constexpr double kYoungSeconds = 0.02;
constexpr double kMostShared = 100;                           // samples; more would say too much about one thread

std::uint64_t counter() {
    LARGE_INTEGER now{};
    ::QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

std::uint64_t counterRate() {
    LARGE_INTEGER rate{};
    ::QueryPerformanceFrequency(&rate);
    return static_cast<std::uint64_t>(rate.QuadPart);
}

// What a thread's cycles are in time: they count at one speed, whatever the processor's is. The best of a few tries, as another thread
// may take this one's core meanwhile.
double cyclesPerTick() {
    double most = 0;
    for (int i = 0; i < 4; ++i) {
        ULONG64 from = 0;
        ULONG64 to = 0;
        const std::uint64_t start = counter();
        const std::uint64_t end = start + counterRate() / 200;
        ::QueryThreadCycleTime(::GetCurrentThread(), &from);
        std::uint64_t now = start;
        while (now < end) {
            now = counter();
        }
        ::QueryThreadCycleTime(::GetCurrentThread(), &to);
        const double rate = static_cast<double>(to - from) / static_cast<double>(now - start);
        most = rate > most ? rate : most;
    }
    return most;
}

// Waits for the next tick. Windows before 10 1803 has no timer that exact: there all timers are made as exact as they get.
class Ticker {
public:
    Ticker() : timer_(::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {
        if (!timer_) {
            timer_.reset(::CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS));
            coarse_ = ::timeBeginPeriod(1) == TIMERR_NOERROR;
        }
        if (!timer_) {
            throw std::runtime_error("Windows gave no timer");
        }
    }
    ~Ticker() {
        if (coarse_) {
            ::timeEndPeriod(1);
        }
    }
    Ticker(const Ticker&) = delete;
    Ticker& operator=(const Ticker&) = delete;

    // False: one of `ends` is set.
    bool wait(double seconds, HANDLE first, HANDLE second) {
        const HANDLE all[] = {first, second, timer_.get()};
        if (seconds <= 0) {
            return ::WaitForMultipleObjects(2, all, FALSE, 0) == WAIT_TIMEOUT;
        }
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(seconds * 1e7);
        ::SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE);
        return ::WaitForMultipleObjects(3, all, FALSE, INFINITE) == WAIT_OBJECT_0 + 2;
    }

private:
    Handle timer_;
    bool coarse_ = false;
};

std::string windowsMessage() {
    return std::system_category().message(static_cast<int>(::GetLastError()));
}

} // namespace

class Sampler::Recording {
public:
    Recording(std::uint32_t pid, std::uint32_t rate);
    ~Recording() { endHelpers(); }

    void run(HANDLE stop, const std::function<void()>& ready);
    Trace finish();
    const Counts& counts() const { return counts_; }

private:
    // One of the program's. The ticking thread's, but what a helper needs is the helper's while `pending`.
    struct Target {
        Handle thread;
        DWORD id = 0;
        ULONG64 cycles = 0;
        double owed = 0;            // CPU time without a sample, in samples
        std::uint64_t since = 0;    // the tick that saw it first
        bool young = false;
        std::atomic<bool> pending{false};
        std::uint64_t lastSample = 0;
        std::uint64_t stackLow = 0;
        std::uint64_t stackTop = 0;
    };
    struct Task {
        Target* target = nullptr;
        std::uint32_t count = 0;    // samples it stands for
    };
    struct Taken {
        std::uint64_t time = 0;
        std::uint32_t tid = 0;
        std::size_t firstFrame = 0;
        std::size_t frameCount = 0;
    };

    void listThreads(std::uint64_t now, bool first);
    void tick(std::uint64_t now);
    void give(Target& target, std::uint32_t count);
    void help();
    bool stopAndCopy(Target& target, CONTEXT& context, std::byte* copy, std::size_t& size, std::uint64_t& held) const;
    void keep(const Task& task, std::uint64_t time, const std::vector<std::uint64_t>& frames, bool whole);
    void endHelpers();

    const std::uint32_t pid_;
    const std::uint32_t rate_;
    const std::uint64_t perSecond_ = counterRate();
    Handle process_;
    std::string program_;
    std::unique_ptr<LoadedModules> modules_;
    Counts counts_;
    std::uint64_t startedAt_ = 0;

    // The ticking thread's.
    double cyclesPerSample_ = 1;
    std::unordered_map<DWORD, std::unique_ptr<Target>> targets_;
    ULONG64 processCycles_ = 0;
    ULONG64 firstCycles_ = 0;
    double shared_ = 0;             // CPU time of threads too young to have an account, in samples
    std::uint64_t listed_ = 0;
    std::vector<Target*> fresh_;

    std::atomic<std::uint32_t> returned_{0};   // samples of threads that were gone

    std::mutex taskMutex_;
    std::condition_variable tasksChanged_;
    std::deque<Task> tasks_;
    std::size_t idle_ = 0;
    bool over_ = false;
    std::vector<std::thread> helpers_;

    std::mutex keptMutex_;
    std::vector<Taken> taken_;
    std::vector<std::uint64_t> frames_;
    std::unordered_multimap<std::uint64_t, std::pair<std::size_t, std::size_t>> stacks_;   // where a stack is in frames_, by its hash
    std::vector<std::uint64_t> held_;
    std::exception_ptr error_;
};

Sampler::Recording::Recording(std::uint32_t pid, std::uint32_t rate) : pid_(pid), rate_(rate) {
    if (rate < kLeastRate || rate > kMostRate) {
        throw std::runtime_error("the rate has to be from " + std::to_string(kLeastRate) + " to " + std::to_string(kMostRate) + " samples a second");
    }
    if (pid == ::GetCurrentProcessId()) {
        throw std::runtime_error("the recorder can't record itself");
    }
    process_.reset(::OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, pid));
    if (!process_) {
        const bool refused = ::GetLastError() == ERROR_ACCESS_DENIED;
        throw std::runtime_error(refused ? "Windows doesn't let codetools record this program: it runs as administrator, as another user, or is protected"
                                         : "there is no such program any more: " + windowsMessage());
    }
    USHORT program = IMAGE_FILE_MACHINE_UNKNOWN;
    USHORT computer = IMAGE_FILE_MACHINE_UNKNOWN;
    if (!::IsWow64Process2(process_.get(), &program, &computer)) {
        throw std::runtime_error("what kind of program it is can't be read: " + windowsMessage());
    }
    if (computer != IMAGE_FILE_MACHINE_AMD64) {
        throw std::runtime_error("only computers with an x64 processor can record programs");
    }
    if (program != IMAGE_FILE_MACHINE_UNKNOWN) {
        throw std::runtime_error("32-bit programs can't be recorded: build it for x64");
    }
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (::QueryFullProcessImageNameW(process_.get(), 0, path.data(), &length)) {
        program_ = std::filesystem::path(path.substr(0, length)).filename().u8string();
    }
    modules_ = std::make_unique<LoadedModules>(process_.get(), pid_);
}

void Sampler::Recording::listThreads(std::uint64_t now, bool first) {
    HPSS snapshot = nullptr;
    if (::PssCaptureSnapshot(process_.get(), PSS_CAPTURE_THREADS, 0, &snapshot) != ERROR_SUCCESS) {
        return;   // it is ending
    }
    HPSSWALK walk = nullptr;
    if (::PssWalkMarkerCreate(nullptr, &walk) == ERROR_SUCCESS) {
        PSS_THREAD_ENTRY entry{};
        while (::PssWalkSnapshot(snapshot, PSS_WALK_THREADS, walk, &entry, sizeof(entry)) == ERROR_SUCCESS) {
            if ((entry.Flags & PSS_THREAD_FLAGS_TERMINATED) != 0 || targets_.count(entry.ThreadId) != 0) {
                continue;
            }
            Handle thread(::OpenThread(THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | SYNCHRONIZE, FALSE, entry.ThreadId));
            if (!thread || ::GetProcessIdOfThread(thread.get()) != pid_) {
                continue;   // gone; its id may be another program's by now
            }
            auto target = std::make_unique<Target>();
            target->thread = std::move(thread);
            target->id = entry.ThreadId;
            target->since = now;
            target->lastSample = target->since;
            target->young = !first;
            if (first) {
                ::QueryThreadCycleTime(target->thread.get(), &target->cycles);
            }
            targets_.emplace(entry.ThreadId, std::move(target));
        }
        ::PssWalkMarkerFree(walk);
    }
    ::PssFreeSnapshot(::GetCurrentProcess(), snapshot);
}

void Sampler::Recording::give(Target& target, std::uint32_t count) {
    target.pending.store(true, std::memory_order_relaxed);
    {
        const std::lock_guard<std::mutex> lock(taskMutex_);
        tasks_.push_back({&target, count});
        if (tasks_.size() > idle_ && helpers_.size() < kMostHelpers) {
            helpers_.emplace_back([this]() { help(); });
        }
    }
    tasksChanged_.notify_one();
}

void Sampler::Recording::tick(std::uint64_t now) {
    const auto seconds = [this](std::uint64_t ticks) { return static_cast<double>(ticks) / static_cast<double>(perSecond_); };
    ULONG64 cycles = processCycles_;
    ::QueryProcessCycleTime(process_.get(), &cycles);
    double unknown = static_cast<double>(cycles - processCycles_);   // of what the process used: not yet known to be whose
    processCycles_ = cycles;
    shared_ += returned_.exchange(0);
    const bool list = shared_ >= 1 || seconds(now - listed_) > kListSeconds;
    if (list) {
        listThreads(now, false);
        listed_ = now;
    }
    fresh_.clear();
    for (auto at = targets_.begin(); at != targets_.end();) {
        Target& target = *at->second;
        if (target.young && seconds(now - target.since) > kYoungSeconds) {
            target.young = false;
        }
        ULONG64 total = target.cycles;
        ::QueryThreadCycleTime(target.thread.get(), &total);
        const double used = static_cast<double>(total - target.cycles);
        target.cycles = total;
        const bool pending = target.pending.load(std::memory_order_acquire);
        if (!target.young) {
            unknown -= used;
            target.owed += used / cyclesPerSample_;
            if (target.owed >= 1 && !pending) {
                const auto count = static_cast<std::uint32_t>(target.owed);
                target.owed -= count;
                give(target, count);
                ++at;
                continue;
            }
        } else if (used > 0 && !pending) {
            fresh_.push_back(&target);
        }
        if (list && !pending && ::WaitForSingleObject(target.thread.get(), 0) == WAIT_OBJECT_0) {
            shared_ += target.owed;
            if (!fresh_.empty() && fresh_.back() == &target) {
                fresh_.pop_back();
            }
            at = targets_.erase(at);
        } else {
            ++at;
        }
    }
    shared_ += unknown / cyclesPerSample_;
    if (shared_ >= 1 && !fresh_.empty()) {
        auto left = static_cast<std::uint32_t>(shared_ < kMostShared ? shared_ : kMostShared);
        const auto each = left / static_cast<std::uint32_t>(fresh_.size());
        for (std::size_t i = 0; i < fresh_.size() && left > 0; ++i) {
            const std::uint32_t count = i + 1 == fresh_.size() ? left : (each > 1 ? each : 1);
            left -= count;
            shared_ -= count;
            give(*fresh_[i], count);
        }
    }
    shared_ = shared_ < kMostShared ? shared_ : kMostShared;
}

void Sampler::Recording::run(HANDLE stop, const std::function<void()>& ready) {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const double perCounter = cyclesPerTick();
    cyclesPerSample_ = perCounter * static_cast<double>(perSecond_) / rate_;
    Ticker ticker;
    startedAt_ = static_cast<std::uint64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    ::QueryProcessCycleTime(process_.get(), &processCycles_);
    firstCycles_ = processCycles_;
    listThreads(counter(), true);
    ready();
    const double interval = static_cast<double>(perSecond_) / rate_;
    std::uint64_t last = counter();
    std::uint64_t checked = last;
    listed_ = last;
    double next = static_cast<double>(last);
    for (;;) {
        next += interval;
        const double wait = next - static_cast<double>(counter());
        if (!ticker.wait(wait / static_cast<double>(perSecond_), stop, process_.get())) {
            break;
        }
        const std::uint64_t now = counter();
        if (wait <= 0) {
            next = static_cast<double>(now);   // no hurry to make up for lost ticks: what is owed is known
        }
        const std::uint64_t gap = (now - last) * 1000000000 / perSecond_;
        counts_.longestGapNs = gap > counts_.longestGapNs ? gap : counts_.longestGapNs;
        last = now;
        ++counts_.ticks;
        tick(now);
        if (now - checked > perSecond_) {
            checked = now;
            modules_->recheck(now);
            const std::lock_guard<std::mutex> lock(keptMutex_);
            counts_.full = taken_.size() >= kMostSamples;
            if (counts_.full || error_) {
                break;
            }
        }
    }
    endHelpers();
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    if (error_) {
        std::rethrow_exception(error_);
    }
    // As of the last tick: the program goes on while the helpers end.
    counts_.samples = taken_.size();
    counts_.notCaught = static_cast<double>(processCycles_ - firstCycles_) / cyclesPerSample_ - static_cast<double>(taken_.size());
    counts_.notCaught = counts_.notCaught > 0 ? counts_.notCaught : 0;
    if (!held_.empty()) {
        std::sort(held_.begin(), held_.end());
        counts_.medianHeldNs = held_[held_.size() / 2] * 1000000000 / perSecond_;
        counts_.longestHeldNs = held_.back() * 1000000000 / perSecond_;
    }
}

void Sampler::Recording::endHelpers() {
    {
        const std::lock_guard<std::mutex> lock(taskMutex_);
        over_ = true;
    }
    tasksChanged_.notify_all();
    for (std::thread& helper : helpers_) {
        helper.join();
    }
    helpers_.clear();
}

// Nothing here may take longer than it must, or throw: the thread stands still meanwhile, and only this lets it go on.
bool Sampler::Recording::stopAndCopy(Target& target, CONTEXT& context, std::byte* copy, std::size_t& size, std::uint64_t& held) const {
    size = 0;
    const HANDLE thread = target.thread.get();
    if (::SuspendThread(thread) == static_cast<DWORD>(-1)) {
        return false;
    }
    // Waits until it has stopped: when it is waiting for a core, until it gets one.
    const bool known = ::GetThreadContext(thread, &context) != FALSE;
    const std::uint64_t from = counter();
    if (known) {
        const auto stack = reinterpret_cast<const void*>(context.Rsp);
        if (context.Rsp < target.stackLow || context.Rsp >= target.stackTop) {
            MEMORY_BASIC_INFORMATION memory{};
            ::VirtualQueryEx(process_.get(), stack, &memory, sizeof(memory));
            target.stackLow = reinterpret_cast<std::uint64_t>(memory.AllocationBase);
            target.stackTop = reinterpret_cast<std::uint64_t>(memory.BaseAddress) + memory.RegionSize;
        }
        const std::uint64_t used = target.stackTop - context.Rsp;
        SIZE_T read = 0;
        ::ReadProcessMemory(process_.get(), stack, copy, used < kMostStack ? static_cast<std::size_t>(used) : kMostStack, &read);
        size = read;
    }
    ::ResumeThread(thread);
    held = counter() - from;
    return known;
}

void Sampler::Recording::help() {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    const Pages copy(static_cast<std::byte*>(::VirtualAlloc(nullptr, kMostStack, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)));
    StackWalker walker(*modules_);
    std::vector<std::uint64_t> frames;
    std::unique_lock<std::mutex> lock(taskMutex_);
    for (;;) {
        ++idle_;
        tasksChanged_.wait(lock, [this]() { return over_ || !tasks_.empty(); });
        --idle_;
        if (tasks_.empty()) {
            return;
        }
        const Task task = tasks_.front();
        tasks_.pop_front();
        lock.unlock();
        try {
            if (!copy) {
                throw std::bad_alloc();
            }
            CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            std::size_t size = 0;
            std::uint64_t held = 0;
            const std::uint64_t time = counter();
            if (stopAndCopy(*task.target, context, copy.get(), size, held)) {
                const bool whole = walker.walk(context, copy.get(), size, frames);
                keep(task, time, frames, whole);
                const std::lock_guard<std::mutex> keeping(keptMutex_);
                held_.push_back(held);
            } else {
                returned_ += task.count;
                const std::lock_guard<std::mutex> keeping(keptMutex_);
                ++counts_.failed;
            }
        } catch (...) {
            const std::lock_guard<std::mutex> keeping(keptMutex_);
            error_ = std::current_exception();
        }
        task.target->pending.store(false, std::memory_order_release);   // it may be gone from here on
        lock.lock();
    }
}

void Sampler::Recording::keep(const Task& task, std::uint64_t time, const std::vector<std::uint64_t>& frames, bool whole) {
    std::uint64_t hash = 14695981039346656037u;
    for (const std::uint64_t frame : frames) {
        hash = (hash ^ frame) * 1099511628211u;
        hash ^= hash >> 32;
    }
    Target& target = *task.target;
    const std::uint64_t interval = perSecond_ / rate_;
    const std::lock_guard<std::mutex> lock(keptMutex_);
    std::pair<std::size_t, std::size_t> place(0, 0);
    const auto [from, to] = stacks_.equal_range(hash);
    for (auto at = from; at != to && place.second == 0; ++at) {
        if (at->second.second == frames.size() && std::equal(frames.begin(), frames.end(), frames_.begin() + static_cast<std::ptrdiff_t>(at->second.first))) {
            place = at->second;
        }
    }
    if (place.second == 0) {
        place = {frames_.size(), frames.size()};
        frames_.insert(frames_.end(), frames.begin(), frames.end());
        stacks_.emplace(hash, place);
    }
    // What it used since its last sample counts from there on, an interval each.
    for (std::uint32_t i = 0; i < task.count; ++i) {
        const std::uint64_t back = interval * i;
        const std::uint64_t at = time > target.lastSample + back ? time - back : target.lastSample;
        taken_.push_back({at, target.id, place.first, place.second});
    }
    target.lastSample = time;
    counts_.cut += whole ? 0 : task.count;
}

Trace Sampler::Recording::finish() {
    Trace trace;
    trace.processes[pid_] = program_;
    trace.sampleNs = 1000000000 / rate_;
    trace.ticksPerSecond = perSecond_;
    trace.startedAt = startedAt_;
    std::stable_sort(taken_.begin(), taken_.end(), [](const Taken& a, const Taken& b) { return a.time < b.time; });
    trace.samples.reserve(taken_.size());
    for (const Taken& taken : taken_) {
        Sample sample;
        sample.time = taken.time;
        sample.pid = pid_;
        sample.tid = taken.tid;
        sample.firstFrame = taken.firstFrame;
        sample.frameCount = taken.frameCount;
        trace.samples.push_back(sample);
    }
    taken_ = {};
    trace.frames = std::move(frames_);
    trace.modules = modules_->take();
    std::stable_sort(trace.modules.begin(), trace.modules.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    return trace;
}

Sampler::Sampler(std::uint32_t pid, std::uint32_t rate) : recording_(std::make_unique<Recording>(pid, rate)) {}
Sampler::~Sampler() = default;

void Sampler::run(void* stop, const std::function<void()>& ready) {
    recording_->run(stop, ready);
}

Trace Sampler::finish() {
    return recording_->finish();
}

const Sampler::Counts& Sampler::counts() const {
    return recording_->counts();
}

} // namespace profile
