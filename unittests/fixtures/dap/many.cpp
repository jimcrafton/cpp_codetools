// Three threads; the last one crashes. For a core dump: make_cores.sh.
#include <chrono>
#include <thread>

void crash() {
    volatile int* p = nullptr;
    *p = 1;
}

int main() {
    std::thread sleeps([] { std::this_thread::sleep_for(std::chrono::seconds(9)); });
    std::thread crashes([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        crash();
    });
    sleeps.join();
    crashes.join();
}
