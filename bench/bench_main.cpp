// cpptools_bench: performance numbers for the parts of the IDE that don't need a window.
//
//   cpptools_bench --source <tree> --build <folder with compile_commands.json> [--label name] [--phase lex|clang|index|all]
//                  [--lex-limit N] [--keystrokes N] [--clang-files N] [--index-limit N] [--threads N]
//                  [--skip folder]... [--out results.json]
//   cpptools_bench --source <tree> --build <folder> --emit-flags <file> <compile_flags.txt>
//
// Results go to stdout (a summary) and, with --out, to a JSON file (everything). Run a Release build: a Debug build's
// numbers say little. See docs/benchmarks.md.

#include "bench_phases.h"

#include <clang-c/Index.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;

void usage() {
    std::cerr << "usage: cpptools_bench --source <tree> --build <folder with compile_commands.json> [--label name]\n"
                 "         [--phase lex|clang|index|all] [--lex-limit N] [--keystrokes N] [--clang-files N]\n"
                 "         [--index-limit N] [--threads N] [--skip folder]... [--out results.json]\n"
                 "       cpptools_bench --source <tree> --build <folder> --emit-flags <file> <compile_flags.txt>\n";
}

std::size_t number(const std::string& text) {
    return static_cast<std::size_t>(std::stoull(text));
}

std::string toString(CXString text) {
    const char* raw = clang_getCString(text);
    std::string result = raw != nullptr ? raw : "";
    clang_disposeString(text);
    return result;
}

std::string timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local = {};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &local);
    return buffer;
}

} // namespace

int main(int argc, char** argv) {
    bench::Options options;
    options.skipFolders = { ".git", ".vs", "node_modules" };
    std::string phase = "all";
    std::string outPath;
    std::string emitFile;
    std::string emitOut;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (arg == "--source" && hasValue) {
                options.source = fs::u8path(argv[++i]);
            } else if (arg == "--build" && hasValue) {
                options.build = fs::u8path(argv[++i]);
            } else if (arg == "--label" && hasValue) {
                options.label = argv[++i];
            } else if (arg == "--phase" && hasValue) {
                phase = argv[++i];
            } else if (arg == "--lex-limit" && hasValue) {
                options.lexLimit = number(argv[++i]);
            } else if (arg == "--keystrokes" && hasValue) {
                options.keystrokes = number(argv[++i]);
            } else if (arg == "--clang-files" && hasValue) {
                options.clangFiles = number(argv[++i]);
            } else if (arg == "--index-limit" && hasValue) {
                options.indexLimit = number(argv[++i]);
            } else if (arg == "--threads" && hasValue) {
                options.threads = static_cast<unsigned>(number(argv[++i]));
            } else if (arg == "--skip" && hasValue) {
                options.skipFolders.push_back(argv[++i]);
            } else if (arg == "--out" && hasValue) {
                outPath = argv[++i];
            } else if (arg == "--emit-flags" && i + 2 < argc) {
                emitFile = argv[++i];
                emitOut = argv[++i];
            } else {
                usage();
                return 2;
            }
        }
    } catch (const std::exception&) {
        usage();
        return 2;
    }
    if (options.source.empty() || options.build.empty()) {
        usage();
        return 2;
    }
    options.source = fs::absolute(options.source).lexically_normal();
    options.build = fs::absolute(options.build).lexically_normal();
    if (options.label.empty()) {
        options.label = options.source.filename().u8string();
    }

    if (!emitFile.empty()) {
        if (!bench::writeCompileFlags(options, fs::absolute(fs::u8path(emitFile)), fs::u8path(emitOut))) {
            std::cerr << "no project flags found for " << emitFile << "\n";
            return 1;
        }
        return 0;
    }

#ifndef NDEBUG
    std::cerr << "warning: this is a Debug build; its numbers are not meaningful. Build Release.\n";
#endif

    bench::Json json;
    json.beginObject();
    json.value("label", options.label);
    json.value("when", timestamp());
    json.value("phase", phase);
    json.value("source", bench::pathText(options.source));
    json.value("build", bench::pathText(options.build));
#ifdef NDEBUG
    json.value("release", true);
#else
    json.value("release", false);
#endif
    json.value("hardwareThreads", static_cast<std::size_t>(std::thread::hardware_concurrency()));
    json.value("libclang", toString(clang_getClangVersion()));

    try {
        if (phase == "lex" || phase == "all") {
            bench::runLexPhase(options, json);
        }
        if (phase == "clang" || phase == "all") {
            bench::runClangPhase(options, json);
        }
        if (phase == "index" || phase == "all") {
            bench::runIndexPhase(options, json);
        }
    } catch (const std::exception& e) {
        std::cerr << "cpptools_bench: " << e.what() << "\n";
        return 1;
    }
    json.endObject();

    if (!outPath.empty()) {
        std::ofstream out(fs::u8path(outPath), std::ios::binary);
        out << json.text() << "\n";
        if (!out) {
            std::cerr << "could not write " << outPath << "\n";
            return 1;
        }
        std::cout << "results: " << outPath << "\n";
    }
    return 0;
}
