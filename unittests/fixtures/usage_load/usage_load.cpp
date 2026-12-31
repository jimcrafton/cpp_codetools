// Holds 100 MB and keeps one core busy until it is killed (or for a minute), after saying "ready". For Process::usage()'s test.
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <vector>

int main() {
    const std::vector<char> held(std::size_t{100} << 20, 1);
    std::puts("ready");
    std::fflush(stdout);
    volatile std::size_t at = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    while (std::chrono::steady_clock::now() < end) {
        for (int i = 0; i < 100000; ++i) {
            at = (at + static_cast<std::size_t>(held[at])) % held.size();
        }
    }
    return 0;
}
