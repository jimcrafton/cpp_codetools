// Records what the threads of a program do by stopping each for a few microseconds and reading its stack (library `profile_sampler`:
// 64-bit Windows only, with the user's own rights). See docs/profiler-plan.md, "The sampler".
#pragma once

#include <profile/trace.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace profile {

class Sampler {
public:
    static constexpr std::uint32_t kLeastRate = 10;
    static constexpr std::uint32_t kMostRate = 4000;

    struct Counts {
        std::size_t samples = 0;
        std::size_t cut = 0;          // of them: with only a part of their callers
        std::size_t failed = 0;       // attempts at a thread that had ended
        double notCaught = 0;         // CPU time no sample stands for, in samples
        std::size_t ticks = 0;
        std::uint64_t longestGapNs = 0;    // between two ticks
        std::uint64_t medianHeldNs = 0;    // how long a thread was stopped
        std::uint64_t longestHeldNs = 0;
        bool full = false;            // it ended because there was no room for more
    };

    // `rate`: samples for each second of a thread's CPU time. The program may be running, or wait to be resumed. Throws
    // std::runtime_error with a message for the user when it can't be recorded.
    Sampler(std::uint32_t pid, std::uint32_t rate);
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;

    // Records until `stop` (an event's HANDLE) is set or the program has ended. Once. `ready`: it is recording.
    // No thread is stopped any more when it returns or throws.
    void run(void* stop, const std::function<void()>& ready);
    Trace finish();   // once, after run()
    const Counts& counts() const;

private:
    class Recording;
    std::unique_ptr<Recording> recording_;
};

} // namespace profile
