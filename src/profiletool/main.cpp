// codetools_profile: what a CPU recording says, as tables or JSON (docs/profiler-plan.md).
#include <profile/pdbsymbols.h>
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
    "    The functions a program spent its CPU time in. The recording is a .diagsession of Visual Studio's CPU Usage tool, or an .etl.\n\n"
    "    --symbols <folder>   look for PDBs here first (can be given more than once)\n"
    "    --pid <number>       the process; without it, the one with the most samples\n"
    "    --top <number>       how many functions (default 20; 0: all)\n"
    "    --by own|total       own: time in the function itself (default); total: with what it calls\n"
    "    --inlined            give inlined functions rows of their own\n"
    "    --json               one JSON object, for programs\n";

struct Options {
    std::filesystem::path recording;
    std::vector<std::filesystem::path> folders;
    profile::ReportOptions report;
    std::size_t top = 20;
    bool byTotal = false;
    bool json = false;
};

unsigned long number(const std::wstring& text) {
    std::size_t used = 0;
    unsigned long value = 0;
    try {
        value = std::stoul(text, &used);
    } catch (const std::exception&) {
        used = 0;
    }
    if (used == 0 || used != text.size() || text[0] == L'-') {
        throw std::invalid_argument("not a number: " + std::filesystem::path(text).u8string());
    }
    return value;
}

Options parse(const std::vector<std::wstring>& arguments) {
    if (arguments.size() < 2 || arguments[0] != L"report") {
        throw std::invalid_argument("");
    }
    Options options;
    options.recording = arguments[1];
    for (std::size_t i = 2; i < arguments.size(); ++i) {
        const std::wstring& name = arguments[i];
        const auto value = [&]() -> const std::wstring& {
            if (i + 1 == arguments.size()) {
                throw std::invalid_argument("a value is missing after " + std::filesystem::path(name).u8string());
            }
            return arguments[++i];
        };
        if (name == L"--symbols") {
            options.folders.emplace_back(value());
        } else if (name == L"--pid") {
            options.report.pid = number(value());
        } else if (name == L"--top") {
            options.top = number(value());
        } else if (name == L"--by") {
            const std::wstring& by = value();
            if (by != L"own" && by != L"total") {
                throw std::invalid_argument("--by takes own or total");
            }
            options.byTotal = by == L"total";
        } else if (name == L"--inlined") {
            options.report.inlined = true;
        } else if (name == L"--json") {
            options.json = true;
        } else {
            throw std::invalid_argument("unknown option " + std::filesystem::path(name).u8string());
        }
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

void printJson(const profile::Report& report, const profile::Trace& trace, const std::vector<std::string>& problems, std::size_t top) {
    std::printf("{\"process\": %s, \"pid\": %u, \"samples\": %zu, \"withoutStack\": %zu, \"sampleNs\": %llu, \"lostEvents\": %llu,\n \"problems\": [",
                quoted(report.process).c_str(), report.pid, report.samples, report.withoutStack,
                static_cast<unsigned long long>(report.sampleNs), static_cast<unsigned long long>(trace.lostEvents));
    for (std::size_t i = 0; i < problems.size(); ++i) {
        std::printf("%s%s", i == 0 ? "" : ", ", quoted(problems[i]).c_str());
    }
    std::printf("],\n \"functions\": [");
    for (std::size_t i = 0; i < top; ++i) {
        const profile::FunctionRow& row = report.rows[i];
        std::printf("%s\n  {\"module\": %s, \"function\": %s, \"file\": %s, \"line\": %u, \"own\": %zu, \"total\": %zu, \"twins\": [", i == 0 ? "" : ",",
                    quoted(row.module).c_str(), quoted(row.function).c_str(), quoted(row.file).c_str(), row.line, row.own, row.total);
        for (std::size_t twin = 0; twin < row.twins.size(); ++twin) {
            std::printf("%s%s", twin == 0 ? "" : ", ", quoted(row.twins[twin]).c_str());
        }
        std::printf("]}");
    }
    std::printf("\n]}\n");
}

void printTable(const profile::Report& report, const profile::Trace& trace, const std::vector<std::string>& problems, std::size_t top) {
    const double all = report.samples == 0 ? 1.0 : static_cast<double>(report.samples);
    std::printf("%s (%u): %zu samples", report.process.c_str(), report.pid, report.samples);
    if (report.sampleNs != 0) {
        std::printf(", %.0f ms of CPU", all * static_cast<double>(report.sampleNs) / 1e6);
    }
    std::printf("\n");
    if (report.withoutStack != 0) {
        std::printf("Left out: %zu samples without a stack\n", report.withoutStack);
    }
    if (trace.lostEvents != 0) {
        std::printf("Lost while recording: %llu events, so the numbers are too low\n", static_cast<unsigned long long>(trace.lostEvents));
    }
    for (const std::string& problem : problems) {
        std::printf("%s\n", problem.c_str());
    }
    std::printf("\n    Own   Total  Samples  Function\n");
    for (std::size_t i = 0; i < top; ++i) {
        const profile::FunctionRow& row = report.rows[i];
        std::printf("%6.1f%% %6.1f%% %8zu  %s!%s", 100.0 * static_cast<double>(row.own) / all, 100.0 * static_cast<double>(row.total) / all, row.own,
                    row.module.c_str(), row.function.empty() ? "(no name)" : row.function.c_str());
        if (!row.twins.empty()) {
            std::printf(" (or one of %zu others with the same code)", row.twins.size());
        }
        if (row.line != 0) {
            std::printf("  %s:%u", std::filesystem::u8path(row.file).filename().u8string().c_str(), row.line);
        }
        std::printf("\n");
    }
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
        const profile::Trace trace = profile::readRecording(options.recording);
        profile::PdbSymbols symbols(options.folders);
        profile::Report report = profile::makeReport(trace, symbols, options.report);
        if (report.samples == 0) {
            throw std::runtime_error(options.report.pid == 0 ? "there are no samples with stacks in it" : "there are no samples of that process in it");
        }
        if (options.byTotal) {
            std::stable_sort(report.rows.begin(), report.rows.end(),
                             [](const profile::FunctionRow& a, const profile::FunctionRow& b) { return a.total > b.total; });
        }
        const std::size_t top = options.top == 0 || options.top > report.rows.size() ? report.rows.size() : options.top;
        (options.json ? printJson : printTable)(report, trace, symbols.problems(), top);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", options.recording.u8string().c_str(), e.what());
        return 1;
    }
    return 0;
}
