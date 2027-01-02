// Uses a set amount of the thread's own CPU time, however often the thread has to wait for a core.
#pragma once

#include <windows.h>

#include <cstdint>

inline volatile std::uint64_t kept = 0;

inline std::uint64_t cyclesOfThread() {
    ULONG64 cycles = 0;
    ::QueryThreadCycleTime(::GetCurrentThread(), &cycles);
    return cycles;
}

// `units` of a hundredth of 20 ms, on a processor whose threads count 3 billion cycles a second.
__forceinline void spin(int units) {
    const std::uint64_t end = cyclesOfThread() + static_cast<std::uint64_t>(units) * 600000;
    std::uint64_t value = kept;
    while (cyclesOfThread() < end) {
        for (int i = 0; i < 2000; ++i) {
            value = value * 6364136223846793005u + 1442695040888963407u;
        }
    }
    kept = value;
}
