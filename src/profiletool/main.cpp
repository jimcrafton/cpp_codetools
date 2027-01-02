// codetools_profile: what a CPU recording says, as tables or JSON (docs/profiler-plan.md).
#include <profile/pdbsymbols.h>
#include <profile/profile.h>
#include <profile/recording.h>
#include <profile/report.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <crtdbg.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr const char* kUsage =
    "codetools_profile report <recording> [options]\n"
    "    The functions a program spent its CPU time in. The recording is a .diagsession of Visual Studio's CPU Usage tool, an .etl,\n"
    "    or a .ctprofile.\n\n"
    "    --top <number>       how many functions (default 20; 0: all)\n"
    "    --by own|total       own: time in the function itself (default); total: with what it calls\n"
    "    --inlined            give inlined functions rows of their own\n"
    "    --hide-system        time in Windows and the C++ libraries is that of the function that called them\n"
    "    --json               one JSON object, for programs\n\n"
    "codetools_profile convert <recording> --out <file.ctprofile> [options]\n"
    "    Keeps one program's part of a recording, with its names and lines: it needs no PDB afterwards.\n\n"
    "    --preset, --commit, --note <text>   kept in the file\n\n"
    "Both, unless the recording is a .ctprofile:\n"
    "    --symbols <folder>   look for PDBs here first (can be given more than once)\n"
    "    --pid <number>       the process; without it, the one with the most samples\n";

struct Options {
    bool convert = false;
    std::filesystem::path recording;
    std::filesystem::path out;
    std::vector<std::filesystem::path> folders;
    std::uint32_t pid = 0;
    std::size_t top = 20;
    bool byTotal = false;
    bool inlined = false;
    bool hideSystem = false;
    bool json = false;
    std::string preset;
    std::string commit;
    std::string note;
};

std::string utf8(const std::wstring& text) {
    return std::filesystem::path(text).u8string();
}

unsigned long number(const std::wstring& text) {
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
    if (arguments.size() < 2 || (arguments[0] != L"report" && arguments[0] != L"convert")) {
        throw std::invalid_argument("");
    }
    Options options;
    options.convert = arguments[0] == L"convert";
    options.recording = arguments[1];
    for (std::size_t i = 2; i < arguments.size(); ++i) {
        const std::wstring& name = arguments[i];
        const auto value = [&]() -> const std::wstring& {
            if (i + 1 == arguments.size()) {
                throw std::invalid_argument("a value is missing after " + utf8(name));
            }
            return arguments[++i];
        };
        if (name == L"--symbols") {
            options.folders.emplace_back(value());
        } else if (name == L"--pid") {
            options.pid = number(value());
        } else if (options.convert && name == L"--out") {
            options.out = value();
        } else if (options.convert && name == L"--preset") {
            options.preset = utf8(value());
        } else if (options.convert && name == L"--commit") {
            options.commit = utf8(value());
        } else if (options.convert && name == L"--note") {
            options.note = utf8(value());
        } else if (!options.convert && name == L"--top") {
            options.top = number(value());
        } else if (!options.convert && name == L"--by") {
            const std::wstring& by = value();
            if (by != L"own" && by != L"total") {
                throw std::invalid_argument("--by takes own or total");
            }
            options.byTotal = by == L"total";
        } else if (!options.convert && name == L"--inlined") {
            options.inlined = true;
        } else if (!options.convert && name == L"--hide-system") {
            options.hideSystem = true;
        } else if (!options.convert && name == L"--json") {
            options.json = true;
        } else {
            throw std::invalid_argument("unknown option " + utf8(name));
        }
    }
    if (options.convert && options.out.empty()) {
        throw std::invalid_argument("convert needs --out");
    }
    return options;
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

struct Result {
    profile::Profile profile;
    std::vector<std::string> problems;   // with PDBs
};

// Without a module: the stacks that are nothing but hidden system code.
profile::Profile::Function functionOf(const profile::Profile& from, const profile::FunctionRow& row) {
    return row.function == profile::Profile::kNone ? profile::Profile::Function{0, "(no caller of yours)", {}} : from.functions[row.function];
}

std::string moduleOf(const profile::Profile& from, const profile::FunctionRow& row) {
    return row.function == profile::Profile::kNone ? "(system)" : from.modules[from.functions[row.function].module];
}

void printJson(const Result& result, const std::vector<profile::FunctionRow>& rows, std::size_t top) {
    const profile::Profile& from = result.profile;
    std::printf("{\"process\": %s, \"pid\": %u, \"samples\": %zu, \"withoutStack\": %llu, \"sampleNs\": %llu, \"lostEvents\": %llu, \"note\": %s,\n \"problems\": [",
                quoted(from.about.program).c_str(), from.about.pid, from.samples.size(), static_cast<unsigned long long>(from.withoutStack),
                static_cast<unsigned long long>(from.sampleNs), static_cast<unsigned long long>(from.lostEvents), quoted(from.about.note).c_str());
    for (std::size_t i = 0; i < result.problems.size(); ++i) {
        std::printf("%s%s", i == 0 ? "" : ", ", quoted(result.problems[i]).c_str());
    }
    std::printf("],\n \"functions\": [");
    for (std::size_t i = 0; i < top; ++i) {
        const profile::FunctionRow& row = rows[i];
        const profile::Profile::Function function = functionOf(from, row);
        std::printf("%s\n  {\"module\": %s, \"function\": %s, \"file\": %s, \"line\": %u, \"own\": %zu, \"total\": %zu, \"twins\": [", i == 0 ? "" : ",",
                    quoted(moduleOf(from, row)).c_str(), quoted(function.name).c_str(),
                    quoted(row.file == profile::Profile::kNone ? std::string() : from.files[row.file].path).c_str(), row.line, row.own, row.total);
        for (std::size_t twin = 0; twin < function.twins.size(); ++twin) {
            std::printf("%s%s", twin == 0 ? "" : ", ", quoted(function.twins[twin]).c_str());
        }
        std::printf("]}");
    }
    std::printf("\n]}\n");
}

void printTable(const Result& result, const std::vector<profile::FunctionRow>& rows, std::size_t top) {
    const profile::Profile& from = result.profile;
    const double all = static_cast<double>(from.samples.size());
    std::printf("%s (%u): %zu samples", from.about.program.c_str(), from.about.pid, from.samples.size());
    if (from.sampleNs != 0) {
        std::printf(", %.0f ms of CPU", all * static_cast<double>(from.sampleNs) / 1e6);
    }
    std::printf("\n");
    if (!from.about.note.empty()) {
        std::printf("Note: %s\n", from.about.note.c_str());
    }
    if (from.withoutStack != 0) {
        std::printf("Left out: %llu samples without a stack\n", static_cast<unsigned long long>(from.withoutStack));
    }
    if (from.lostEvents != 0) {
        std::printf("Lost while recording: %llu events, so the numbers are too low\n", static_cast<unsigned long long>(from.lostEvents));
    }
    for (const std::string& problem : result.problems) {
        std::printf("%s\n", problem.c_str());
    }
    std::printf("\n    Own   Total  Samples  Function\n");
    for (std::size_t i = 0; i < top; ++i) {
        const profile::FunctionRow& row = rows[i];
        const profile::Profile::Function function = functionOf(from, row);
        std::printf("%6.1f%% %6.1f%% %8zu  %s!%s", 100.0 * static_cast<double>(row.own) / all, 100.0 * static_cast<double>(row.total) / all, row.own,
                    moduleOf(from, row).c_str(), function.name.empty() ? "(no name)" : function.name.c_str());
        if (!function.twins.empty()) {
            std::printf(" (or one of %zu others with the same code)", function.twins.size());
        }
        if (row.line != 0 && row.file != profile::Profile::kNone) {
            std::printf("  %s:%u", std::filesystem::u8path(from.files[row.file].path).filename().u8string().c_str(), row.line);
        }
        std::printf("\n");
    }
}

// The processor's name and how many threads it runs. Not the computer's name: a profile may be passed on.
std::string machine() {
    wchar_t name[128] = {};
    DWORD size = sizeof(name) - sizeof(wchar_t);
    ::RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size);
    std::string text = utf8(name);
    text.erase(text.find_last_not_of(' ') + 1);
    return text + ", " + std::to_string(::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)) + " threads";
}

Result read(const Options& options) {
    Result result;
    if (::_wcsicmp(options.recording.extension().c_str(), L".ctprofile") == 0) {
        if (options.convert || options.pid != 0 || !options.folders.empty()) {
            throw std::runtime_error("a .ctprofile is of one program and has its names already");
        }
        result.profile = profile::loadProfile(options.recording);
        return result;
    }
    const profile::Trace trace = profile::readRecording(options.recording);
    profile::PdbSymbols symbols(options.folders);
    result.profile = profile::makeProfile(trace, symbols, options.pid);
    result.problems = symbols.problems();
    return result;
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
    try {
        Result result = read(options);
        if (result.profile.samples.empty()) {
            throw std::runtime_error(options.pid == 0 ? "there are no samples with stacks in it" : "there are no samples of that process in it");
        }
        if (options.convert) {
            profile::Profile::About& about = result.profile.about;
            about.preset = options.preset;
            about.commit = options.commit;
            about.note = options.note;
            about.machine = machine();
            profile::saveProfile(result.profile, options.out);
            for (const std::string& problem : result.problems) {
                std::printf("%s\n", problem.c_str());
            }
            return 0;
        }
        profile::CallTree::Options how;
        how.inlined = options.inlined;
        how.hideSystem = options.hideSystem;
        std::vector<profile::FunctionRow> rows = profile::makeReport(result.profile, how);
        if (options.byTotal) {
            std::stable_sort(rows.begin(), rows.end(), [](const profile::FunctionRow& a, const profile::FunctionRow& b) { return a.total > b.total; });
        }
        const std::size_t top = options.top == 0 || options.top > rows.size() ? rows.size() : options.top;
        (options.json ? printJson : printTable)(result, rows, top);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", options.recording.u8string().c_str(), e.what());
        return 1;
    }
    return 0;
}
