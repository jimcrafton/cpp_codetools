// Spends three quarters of its CPU time in threeParts() and one quarter in onePart(), after saying "ready", until it is killed (or for
// a minute). For the recording test of profile_read_tests.
#include <chrono>
#include <cstdint>
#include <cstdio>

namespace {

using Clock = std::chrono::steady_clock;

volatile std::uint64_t kept = 0;

__forceinline std::uint64_t inlinedStep(std::uint64_t value) {
    for (int i = 0; i < 2000; ++i) {
        value = value * 6364136223846793005u + 1442695040888963407u;
    }
    return value;
}

} // namespace

__declspec(noinline) void threeParts() {
    const auto end = Clock::now() + std::chrono::milliseconds(30);
    while (Clock::now() < end) {
        kept = inlinedStep(kept);
    }
}

__declspec(noinline) void onePart() {
    const auto end = Clock::now() + std::chrono::milliseconds(10);
    while (Clock::now() < end) {
        for (int i = 0; i < 2000; ++i) {
            kept = kept + 1;
        }
    }
}

int main() {
    std::puts("ready");
    std::fflush(stdout);
    const auto end = Clock::now() + std::chrono::minutes(1);
    while (Clock::now() < end) {
        threeParts();
        onePart();
    }
    return 0;
}
