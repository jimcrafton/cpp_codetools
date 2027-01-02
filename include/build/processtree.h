// What a program that isn't a build::Process uses: one the debugger started or attached to (docs/profiler-plan.md, US-2).
#pragma once

#include <build/process.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace build {

struct ProcessHandleCloser {
    void operator()(void* handle) const;
};
using ProcessHandle = std::unique_ptr<void, ProcessHandleCloser>;

// A process of this computer and those it started, as far as they can be found by their parent's pid. It keeps a handle to each, so a pid that
// is used again is never taken for one of them. A child is found within kLookInterval, sooner at first; one that ends before that, or whose
// parent does, can be missed.
// One thread at a time.
class ProcessTree {
public:
    static constexpr std::chrono::milliseconds kLookInterval{2000};   // the list of all processes costs 3 to 6 ms
    static constexpr std::chrono::milliseconds kFirstLook{250};       // doubled each time
    static constexpr std::size_t kMostProcesses = 256;                // explorer.exe has started nearly everything

    explicit ProcessTree(unsigned long pid);

    // The program's file name, UTF-8; empty when it can't be read, and then nothing else can be.
    const std::string& name() const { return name_; }
    // The process itself, not its children.
    bool running() const;
    // As Process::usage(). Nullopt when none of them runs.
    std::optional<ProcessUsage> usage();

private:
    struct Member {
        ProcessHandle process;
        unsigned long pid = 0;
        std::uint64_t created = 0;
        std::string name;
        std::chrono::nanoseconds before{0};   // used before it was found, and not counted
        bool ended = false;
    };
    static std::optional<Member> open(unsigned long pid);
    void look();

    std::string name_;
    std::vector<Member> members_;   // the program first, while it is there
    std::chrono::nanoseconds ended_{0};   // what those that are no longer in members_ used
    std::chrono::milliseconds lookAfter_ = kFirstLook;
    std::chrono::steady_clock::time_point looked_;
    std::chrono::steady_clock::time_point read_;
};

struct ProcessCounts {
    std::size_t threads = 0;
    std::size_t handles = 0;
    std::size_t gdiObjects = 0;
    std::size_t userObjects = 0;
};

// Counts for the processes of a usage, added up. The threads are counted once in ProcessTree::kLookInterval. One thread at a time.
class ProcessCounter {
public:
    ProcessCounts count(const ProcessUsage& usage);

private:
    std::map<unsigned long, std::size_t> threads_;   // by pid
    std::chrono::steady_clock::time_point looked_;
};

} // namespace build
