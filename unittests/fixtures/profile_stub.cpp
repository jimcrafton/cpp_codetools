// Stands in for codetools_collector in ide_tests. PROFILE_STUB_DIR is a folder: the command line and what comes on the input are added to
// calls.txt there, and an empty file there changes what it does: "start.fail", "start.slow" (1 s before it records), "start.hang" (it never
// does), "ends" (it stops by itself), "make.fail", "make.hang" (the profile is never finished).
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#include <windows.h>

int main(int count, char** values) {
    const char* dir = std::getenv("PROFILE_STUB_DIR");
    if (dir == nullptr || count < 3) {
        return 9;
    }
    const std::filesystem::path folder = dir;
    std::string line = values[1];
    std::string out;
    for (int i = 2; i < count; ++i) {
        line += std::string("|") + values[i];
        if (std::string(values[i]) == "--out" && i + 1 < count) {
            out = values[i + 1];
        }
    }
    const auto note = [&](const std::string& what) { std::ofstream(folder / "calls.txt", std::ios::app) << what << "\n"; };
    const auto told = [&](const char* what) { return std::filesystem::exists(folder / what); };
    const auto say = [](const char* what) {
        std::puts(what);
        std::fflush(stdout);
    };
    note(line);
    const HANDLE stop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread([&]() {
        std::string told;
        while (std::getline(std::cin, told)) {
            note(told);
            ::SetEvent(stop);
        }
        note("end");
        ::TerminateProcess(::GetCurrentProcess(), 0);
    }).detach();
    if (told("start.fail")) {
        say("the start went wrong");
        ::TerminateProcess(::GetCurrentProcess(), 1);
    }
    if (told("start.slow")) {
        ::Sleep(1000);
    }
    if (told("start.hang")) {
        ::Sleep(INFINITE);
    }
    say("recording");
    ::WaitForSingleObject(stop, told("ends") ? 200 : INFINITE);
    say("stopping");
    if (told("make.hang")) {
        ::Sleep(INFINITE);
    }
    if (told("make.fail")) {
        say("the file went wrong");
        ::TerminateProcess(::GetCurrentProcess(), 1);
    }
    std::ofstream(out) << "made";
    say("a PDB is missing");
    ::TerminateProcess(::GetCurrentProcess(), 0);
}
