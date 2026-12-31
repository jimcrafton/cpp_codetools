// The program that dap_tests debugs on Linux. Tests find lines by the MARK_ comments, so edit freely.
// Modes (argv[1]): none = compute() and exit 0; spin; loop; crash; abort; throw; threads; env (exit 0 if DEBUG_FIXTURE_ENV is "set here" and there is no HOME); print.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

struct Player {
    int hp;
    std::string name;
};

int watched = 0;

int compute(int a, int b) {
    int sum = a + b; // MARK_SUM
    int doubled = sum * 2; // MARK_AFTER
    Player p{42, "hero"};
    std::vector<int> v{1, 2, 3};
    std::string s = "hello";
    return doubled + static_cast<int>(p.name.size() + v.size() + s.size()) - 12; // MARK_LOCALS
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "spin") {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10)); // MARK_SPIN
        }
    }
    if (mode == "loop") {
        int total = 0;
        for (int i = 0; i < 10; ++i) {
            total += i; // MARK_LOOP
            watched = total;
        }
        return total == 45 ? 0 : 1;
    }
    if (mode == "crash") {
        volatile int* p = nullptr;
        *p = 1; // MARK_CRASH
    }
    if (mode == "abort") {
        std::abort(); // MARK_ABORT
    }
    if (mode == "throw") {
        try {
            throw 7; // MARK_THROW
        } catch (int) {
        }
        return 0;
    }
    if (mode == "threads") {
        std::thread other([] { std::this_thread::sleep_for(std::chrono::seconds(20)); });
        other.detach();
        return compute(3, 4) == 14 ? 0 : 1; // MARK_THREADS
    }
    if (mode == "env") {
        const char* value = std::getenv("DEBUG_FIXTURE_ENV");
        return value != nullptr && std::string(value) == "set here" && std::getenv("HOME") == nullptr ? 0 : 1;
    }
    if (mode == "print") {
        std::puts("out: hello");
        std::fputs("err: hello\n", stderr);
        return 3;
    }
    const int r = compute(3, 4); // MARK_CALL
    return r == 14 ? 0 : 1; // MARK_END
}
