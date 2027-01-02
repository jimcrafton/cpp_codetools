// codetools_collector: records the CPU use of a program into a .ctprofile (docs/profiler-plan.md).
#include <profile/machine.h>
#include <profile/pdbsymbols.h>
#include <profile/profile.h>
#include <profile/sampler.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <crtdbg.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const char* kUsage =
    "codetools_collector sample --pid <number> --out <file.ctprofile> [options]\n"
    "    Records what the threads of a running x64 program do, until it ends or Ctrl+C. It needs no administrator rights.\n\n"
    "    --rate <number>      samples for each second of a thread's CPU time, 10 to 4000 (default 1000)\n"
    "    --seconds <number>   stop after that\n"
    "    --symbols <folder>   look for PDBs here first (can be given more than once)\n"
    "    --preset, --commit, --note <text>   kept in the file\n"
    "    --counts             say how the recording went\n"
    "    --controlled         for programs: a line \"stop\" on the input ends the recording; \"drop\", or the input's end, keeps nothing\n\n"
    "It writes \"recording\" once the program can go on, \"stopping\" when the recording is over, then what to know about the result.\n";

struct Options {
    std::uint32_t pid = 0;
    std::uint32_t rate = 1000;
    std::uint32_t seconds = 0;
    std::filesystem::path out;
    std::vector<std::filesystem::path> folders;
    std::string preset;
    std::string commit;
    std::string note;
    bool counts = false;
    bool controlled = false;
};

std::string utf8(const std::wstring& text) {
    return std::filesystem::path(text).u8string();
}

std::uint32_t number(const std::wstring& text) {
    std::size_t used = 0;
    unsigned long value = 0;
    try {
        value = std::stoul(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used == 0 || used != text.size() || text[0] == L'-') {
        throw std::invalid_argument("not a number: " + utf8(text));
    }
    return value;
}

Options parse(const std::vector<std::wstring>& arguments) {
    if (arguments.empty() || arguments[0] != L"sample") {
        throw std::invalid_argument("");
    }
    Options options;
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        const std::wstring& name = arguments[i];
        const auto value = [&]() -> const std::wstring& {
            if (i + 1 == arguments.size()) {
                throw std::invalid_argument("a value is missing after " + utf8(name));
            }
            return arguments[++i];
        };
        if (name == L"--pid") {
            options.pid = number(value());
        } else if (name == L"--rate") {
            options.rate = number(value());
        } else if (name == L"--seconds") {
            options.seconds = number(value());
        } else if (name == L"--out") {
            options.out = value();
        } else if (name == L"--symbols") {
            options.folders.emplace_back(value());
        } else if (name == L"--preset") {
            options.preset = utf8(value());
        } else if (name == L"--commit") {
            options.commit = utf8(value());
        } else if (name == L"--note") {
            options.note = utf8(value());
        } else if (name == L"--counts") {
            options.counts = true;
        } else if (name == L"--controlled") {
            options.controlled = true;
        } else {
            throw std::invalid_argument("unknown option " + utf8(name));
        }
    }
    if (options.pid == 0 || options.out.empty()) {
        throw std::invalid_argument("sample needs --pid and --out");
    }
    return options;
}

HANDLE gStop = nullptr;                 // for Ctrl+C
std::atomic<bool> gDropped{false};
std::atomic<bool> gRecording{true};     // threads may be stopped: this process must end in order

[[noreturn]] void leave() {
    std::fflush(nullptr);
    ::TerminateProcess(::GetCurrentProcess(), 0);
    std::abort();
}

BOOL WINAPI onControl(DWORD) {
    ::SetEvent(gStop);
    return TRUE;
}

// On a thread of its own, to the end of the process.
void hearInput() {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.rfind("stop", 0) == 0) {
            ::SetEvent(gStop);
        } else if (line.rfind("drop", 0) == 0) {
            break;
        }
    }
    gDropped = true;
    ::SetEvent(gStop);
    if (!gRecording) {
        leave();   // nobody wants the file any more
    }
}

void say(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

std::string percent(double part, double all) {
    return std::to_string(static_cast<int>(100.0 * part / all + 0.5)) + "%";
}

// What a reader of the profile has to know.
std::string noteOf(const profile::Sampler::Counts& counts, std::string note) {
    const auto add = [&note](const std::string& text) { note += (note.empty() ? "" : "; ") + text; };
    const double samples = static_cast<double>(counts.samples);
    const double all = samples + counts.notCaught;
    constexpr double kWorthSaying = 0.01;
    constexpr double kLeast = 10;   // samples: less is the end of every recording
    if (counts.notCaught > kLeast && counts.notCaught > all * kWorthSaying) {
        add(percent(counts.notCaught, all) + " of the CPU time is missing: it was used by threads that ended too soon");
    }
    if (static_cast<double>(counts.cut) > samples * kWorthSaying) {
        add(percent(static_cast<double>(counts.cut), samples) + " of the samples have only a part of their callers");
    }
    if (counts.full) {
        add("the recording ended early: it was getting too large");
    }
    return note;
}

int record(const Options& options) {
    const auto hurry = [](DWORD kind) { ::SetPriorityClass(::GetCurrentProcess(), kind); };
    profile::Trace trace;
    std::string note;
    {
        profile::Sampler sampler(options.pid, options.rate);
        hurry(HIGH_PRIORITY_CLASS);
        sampler.run(gStop, [&options]() {
            say("recording");
            if (options.seconds != 0) {
                std::thread([seconds = options.seconds]() {
                    ::Sleep(seconds * 1000);
                    ::SetEvent(gStop);
                }).detach();
            }
        });
        gRecording = false;
        hurry(NORMAL_PRIORITY_CLASS);
        if (gDropped) {
            leave();
        }
        say("stopping");
        const profile::Sampler::Counts& counts = sampler.counts();
        if (options.counts) {
            std::printf("samples %zu, cut %zu, failed %zu, not caught %.1f; ticks %zu, longest gap %.2f ms; held %.1f us, at most %.1f us\n", counts.samples,
                        counts.cut, counts.failed, counts.notCaught, counts.ticks, static_cast<double>(counts.longestGapNs) / 1e6,
                        static_cast<double>(counts.medianHeldNs) / 1e3, static_cast<double>(counts.longestHeldNs) / 1e3);
        }
        if (counts.samples == 0) {
            throw std::runtime_error("the program used too little CPU time for a sample");
        }
        note = noteOf(counts, options.note);
        trace = sampler.finish();
    }
    profile::PdbSymbols symbols(options.folders);
    profile::Profile made = profile::makeProfile(trace, symbols, options.pid);
    made.about.preset = options.preset;
    made.about.commit = options.commit;
    made.about.note = note;
    made.about.machine = profile::thisMachine();
    profile::saveProfile(made, options.out);
    for (const std::string& problem : symbols.problems()) {
        say(problem);
    }
    return 0;
}

} // namespace

int wmain(int count, wchar_t** values) {
    _setmode(_fileno(stdout), _O_BINARY);   // UTF-8 as it is
    // Started by programs: a message box would wait forever.
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    for (const int kind : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
    }
    Options options;
    try {
        options = parse(std::vector<std::wstring>(values + 1, values + count));
    } catch (const std::invalid_argument& e) {
        std::fprintf(stderr, "%s%s%s", e.what(), *e.what() == '\0' ? "" : "\n\n", kUsage);
        return 2;
    }
    gStop = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);   // to the end of the process
    ::SetConsoleCtrlHandler(onControl, TRUE);
    if (options.controlled) {
        std::thread(hearInput).detach();
    }
    int result = 0;
    try {
        result = record(options);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        result = 1;
    }
    std::fflush(nullptr);
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(result));   // hearInput() may be reading
    return result;
}
