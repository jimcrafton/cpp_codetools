// What profile_sampler's tests record. The first argument says what it does, until it is ended or for a minute:
//   shares              burn30() 30% of its CPU time, burn70() 70%: 10 of them inlinedPart(), 15 dllPart(), 15 recursivePart(), 10 each
//                       of two instantiations of templatePart(), 10 its own
//   deep <n>            busy below n calls of down()
//   crowd <n> <m>       n threads that each do what shares does, and m that wait
//   churn               one thread after the other, each for a fraction of a millisecond
//   made                busy in spinning(), called from code made while it runs
//   quick               20 ms, then it ends
#include "sampled_spin.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern "C" __declspec(dllimport) void dllPart();

__forceinline void inlinedPart() {
    spin(10);
}

__declspec(noinline) void recursivePart(int depth) {
    if (depth == 0) {
        spin(15);
    } else {
        recursivePart(depth - 1);
        kept = kept + 1;   // not a jump
    }
}

template <typename T>
__declspec(noinline) void templatePart() {
    spin(10);
    kept = kept + sizeof(T);   // so that the linker doesn't make them one
}

__declspec(noinline) void burn30() {
    spin(30);
}

__declspec(noinline) void burn70() {
    inlinedPart();
    dllPart();
    recursivePart(20);
    templatePart<int>();
    templatePart<double>();
    spin(10);
}

__declspec(noinline) void down(int depth) {
    if (depth == 0) {
        spin(50);
    } else {
        down(depth - 1);
        kept = kept + 1;
    }
}

__declspec(noinline) void spinning() {
    spin(50);
}

// push rbp; mov rbp, rsp; sub rsp, 32; call rcx; add rsp, 32; pop rbp; ret
using Caller = void (*)(void (*)());
Caller makeCaller() {
    constexpr unsigned char kCode[] = {0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC, 0x20, 0xFF, 0xD1, 0x48, 0x83, 0xC4, 0x20, 0x5D, 0xC3};
    void* const page = ::VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::memcpy(page, kCode, sizeof(kCode));
    DWORD before = 0;
    ::VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &before);
    return reinterpret_cast<Caller>(page);
}

int main(int count, char** values) {
    const std::string what = count > 1 ? values[1] : "";
    const auto number = [&](int at) { return count > at ? std::atoi(values[at]) : 0; };
    std::puts("ready");
    std::fflush(stdout);
    if (what == "quick") {
        spin(100);
        return 0;
    }
    std::thread([]() {
        ::Sleep(60000);
        ::ExitProcess(0);
    }).detach();
    if (what == "deep") {
        for (;;) {
            down(number(2));
        }
    }
    if (what == "churn") {
        for (;;) {
            std::thread([]() { spin(1); }).join();
        }
    }
    if (what == "made") {
        const Caller caller = makeCaller();
        for (;;) {
            caller(&spinning);
        }
    }
    if (what == "crowd") {
        for (int i = 0; i < number(3); ++i) {
            std::thread([]() { ::Sleep(INFINITE); }).detach();
        }
        for (int i = 1; i < number(2); ++i) {
            std::thread([]() {
                for (;;) {
                    burn30();
                    burn70();
                }
            }).detach();
        }
    }
    for (;;) {
        burn30();
        burn70();
    }
}
