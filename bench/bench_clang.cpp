// libclang phase: what the editor's semantic work costs per file, and what code completion (roadmap feature 22) would.
//
// Per translation unit, with the flags the IDE would use (compileFlagsFor, the selected build's compile_commands.json):
//   - flags lookup
//   - cpptools::Session: first parse, reparse after an edit below the includes (preamble reused), reparse after an
//     edit to the includes (preamble rebuilt)
//   - clang_codeCompleteAt at the start of the largest function body (everything in scope: the expensive case), with
//     the Session's parse options and with CXTranslationUnit_CacheCompletionResults added (what
//     clang_defaultEditingTranslationUnitOptions() would add; parser.cpp leaves it out)
//   - cpptools::CompletionSession, what the editor completes with (feature 22): the first request, requests after edits
//     with no refresh between, the idle refresh, and what the first two units add to the process's memory

#include "bench_phases.h"

#include <cpptools/compileflags.h>
#include <cpptools/completionsession.h>
#include <cpptools/parser.h>

#include <clang-c/CXCompilationDatabase.h>
#include <clang-c/Index.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>

namespace bench {

namespace {

namespace fs = std::filesystem;

std::string toString(CXString text) {
    const char* raw = clang_getCString(text);
    std::string result = raw != nullptr ? raw : "";
    clang_disposeString(text);
    return result;
}

// The same options as cpptools::Session (src/parser.cpp parseOptions()).
unsigned sessionParseOptions() {
    return CXTranslationUnit_PrecompiledPreamble | CXTranslationUnit_CreatePreambleOnFirstParse |
           CXTranslationUnit_SkipFunctionBodies | CXTranslationUnit_LimitSkipFunctionBodiesToPreamble |
           CXTranslationUnit_KeepGoing;
}

// 1-based line and byte column of `offset` in `text`.
void lineColumnOf(const std::string& text, std::size_t offset, unsigned& line, unsigned& column) {
    line = 1;
    column = 1;
    for (std::size_t i = 0; i < offset && i < text.size(); ++i) {
        if (text[i] == '\n') {
            ++line;
            column = 1;
        } else {
            ++column;
        }
    }
}

struct CompletionRun {
    bool done = false;
    double parseMs = 0.0;
    double reparseMs = 0.0;     // after an edit below the includes
    double firstMs = 0.0;       // first completion request
    double againMs = 0.0;       // median of the next ones
    std::size_t results = 0;
    double afterEditMs = 0.0;   // a line typed just before the completion point, then a request with no reparse first
    double afterEditAgainMs = 0.0;
};

// Parses `path` on its own index with `options`, reparses once with an edit at the end, then completes at
// `offset` four times.
CompletionRun completeAt(const std::string& path, const std::string& content, const std::vector<std::string>& args,
                         std::size_t offset, unsigned options) {
    CompletionRun run;
    CXIndex index = clang_createIndex(0, 0);
    std::vector<const char*> argv;
    for (const std::string& arg : args) {
        argv.push_back(arg.c_str());
    }
    CXUnsavedFile unsaved = { path.c_str(), content.c_str(), static_cast<unsigned long>(content.size()) };
    CXTranslationUnit unit = nullptr;
    CXErrorCode error = CXError_Failure;
    run.parseMs = timeMs([&]() {
        error = clang_parseTranslationUnit2(index, path.c_str(), argv.data(), static_cast<int>(argv.size()), &unsaved, 1,
                                            options, &unit);
    });
    if (error != CXError_Success || unit == nullptr) {
        clang_disposeIndex(index);
        return run;
    }
    const std::string edited = content + "\n// bench edit\n";
    CXUnsavedFile editedFile = { path.c_str(), edited.c_str(), static_cast<unsigned long>(edited.size()) };
    run.reparseMs = timeMs([&]() { clang_reparseTranslationUnit(unit, 1, &editedFile, clang_defaultReparseOptions(unit)); });

    unsigned line = 0;
    unsigned column = 0;
    lineColumnOf(edited, offset, line, column);
    std::vector<double> again;
    for (std::size_t attempt = 0; attempt < 4; ++attempt) {
        CXCodeCompleteResults* results = nullptr;
        const double ms = timeMs([&]() {
            results = clang_codeCompleteAt(unit, path.c_str(), line, column, &editedFile, 1, clang_defaultCodeCompleteOptions());
        });
        if (attempt == 0) {
            run.firstMs = ms;
            run.results = results != nullptr ? results->NumResults : 0;
        } else {
            again.push_back(ms);
        }
        if (results != nullptr) {
            clang_disposeCodeCompleteResults(results);
        }
    }
    run.againMs = summarize(again).median;

    // What a completion translation unit that was not refreshed since the last edit would cost: the text changes just
    // before the completion point, and the request carries it (libclang reparses inside codeCompleteAt).
    const std::string typed = "int benchTyped = 0;\n";
    std::string afterEdit = edited;
    afterEdit.insert(offset, typed);
    CXUnsavedFile afterEditFile = { path.c_str(), afterEdit.c_str(), static_cast<unsigned long>(afterEdit.size()) };
    unsigned editLine = 0;
    unsigned editColumn = 0;
    lineColumnOf(afterEdit, offset + typed.size(), editLine, editColumn);
    for (std::size_t attempt = 0; attempt < 2; ++attempt) {
        CXCodeCompleteResults* results = nullptr;
        const double ms = timeMs([&]() {
            results = clang_codeCompleteAt(unit, path.c_str(), editLine, editColumn, &afterEditFile, 1,
                                           clang_defaultCodeCompleteOptions());
        });
        if (attempt == 0) {
            run.afterEditMs = ms;
        } else {
            run.afterEditAgainMs = ms;
        }
        if (results != nullptr) {
            clang_disposeCodeCompleteResults(results);
        }
    }
    run.done = true;
    clang_disposeTranslationUnit(unit);
    clang_disposeIndex(index);
    return run;
}

double toMb(std::size_t bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

// The editor's way (CompletionUnit): a CompletionSession parsed once, then a request after each of five edits.
struct UnitRun {
    bool done = false;
    double parseMs = 0.0;
    double firstMs = 0.0;
    std::vector<double> afterEditMs;
    double refreshMs = 0.0;
    std::size_t results = 0;
};

UnitRun completeInUnit(const std::string& path, const std::string& content, const std::vector<std::string>& args, std::size_t offset) {
    UnitRun run;
    cpptools::CompletionSession unit;
    run.parseMs = timeMs([&]() { run.done = unit.refresh(path, content, args); });
    if (!run.done) {
        return run;
    }
    run.firstMs = timeMs([&]() { run.results = unit.completeAt(content, offset).size(); });
    std::string text = content;
    std::size_t at = offset;
    for (std::size_t edit = 0; edit < 5; ++edit) {
        const std::string typed = "int benchTyped" + std::to_string(edit) + " = 0;\n";
        text.insert(at, typed);
        at += typed.size();
        run.afterEditMs.push_back(timeMs([&]() { unit.completeAt(text, at); }));
    }
    run.refreshMs = timeMs([&]() { unit.refresh(path, text, args); });
    return run;
}

void writeCompletion(Json& out, const std::string& key, const CompletionRun& run) {
    out.beginObject(key);
    out.value("done", run.done);
    out.value("parseMs", run.parseMs);
    out.value("reparseMs", run.reparseMs);
    out.value("firstCompletionMs", run.firstMs);
    out.value("nextCompletionMs", run.againMs);
    out.value("results", run.results);
    out.value("afterEditMs", run.afterEditMs);
    out.value("afterEditAgainMs", run.afterEditAgainMs);
    out.endObject();
}

bool isSourceFile(const fs::path& path) {
    std::string extension = path.extension().u8string();
    for (char& c : extension) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return extension == ".c" || extension == ".cc" || extension == ".cpp" || extension == ".cxx";
}

bool isUnder(const fs::path& path, const fs::path& root) {
    const std::string p = pathText(path.lexically_normal());
    std::string r = pathText(root.lexically_normal());
    if (!r.empty() && r.back() != '/') {
        r.push_back('/');
    }
#ifdef _WIN32
    if (p.size() < r.size()) {
        return false;
    }
    for (std::size_t i = 0; i < r.size(); ++i) {
        char a = p[i];
        char b = r[i];
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return true;
#else
    return p.compare(0, r.size(), r) == 0;
#endif
}

} // namespace

std::vector<fs::path> compileDatabaseFiles(const Options& options, std::string& error) {
    std::vector<fs::path> files;
    CXCompilationDatabase_Error dbError = CXCompilationDatabase_NoError;
    CXCompilationDatabase database = clang_CompilationDatabase_fromDirectory(pathText(options.build).c_str(), &dbError);
    if (dbError != CXCompilationDatabase_NoError || database == nullptr) {
        error = "no compile_commands.json in " + pathText(options.build);
        return files;
    }
    CXCompileCommands commands = clang_CompilationDatabase_getAllCompileCommands(database);
    const unsigned count = clang_CompileCommands_getSize(commands);
    std::set<std::string> seen;
    for (unsigned i = 0; i < count; ++i) {
        CXCompileCommand command = clang_CompileCommands_getCommand(commands, i);
        const fs::path directory = fs::u8path(toString(clang_CompileCommand_getDirectory(command)));
        fs::path file = fs::u8path(toString(clang_CompileCommand_getFilename(command)));
        if (file.is_relative()) {
            file = directory / file;
        }
        file = file.lexically_normal();
        std::error_code ec;
        if (!isSourceFile(file) || !isUnder(file, options.source) || !fs::is_regular_file(file, ec)) {
            continue;
        }
        if (seen.insert(pathText(file)).second) {
            files.push_back(file);
        }
    }
    clang_CompileCommands_dispose(commands);
    clang_CompilationDatabase_dispose(database);
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        error = "compile_commands.json in " + pathText(options.build) + " lists no source files under " +
                pathText(options.source);
    }
    return files;
}

bool writeCompileFlags(const Options& options, const fs::path& file, const fs::path& out) {
    cpptools::setProjectCompileDatabase(pathText(options.source), pathText(options.build));
    const cpptools::CompileFlags flags = cpptools::compileFlagsFor(pathText(file));
    if (!flags.fromProject()) {
        return false;
    }
    std::ofstream stream(out, std::ios::binary);
    for (const std::string& arg : flags.args) {
        stream << arg << "\n";
    }
    return static_cast<bool>(stream);
}

void runClangPhase(const Options& options, Json& out) {
    std::string error;
    const std::vector<fs::path> all = compileDatabaseFiles(options, error);
    out.beginObject("clang");
    out.value("libclang", toString(clang_getClangVersion()));
    if (all.empty()) {
        out.value("error", error);
        out.endObject();
        std::cout << "clang: " << error << "\n";
        return;
    }
    cpptools::setProjectCompileDatabase(pathText(options.source), pathText(options.build));
    const std::vector<fs::path> sample = spreadSample(all, options.clangFiles);
    std::cout << "clang: " << all.size() << " translation units, timing " << sample.size() << "\n";

    std::vector<double> flagsMs;
    std::vector<double> firstMs;
    std::vector<double> reparseMs;
    std::vector<double> preambleMs;
    std::vector<double> completeFirstMs;
    std::vector<double> completeAgainMs;
    std::vector<double> cachedParseMs;
    std::vector<double> cachedReparseMs;
    std::vector<double> cachedCompleteFirstMs;
    std::vector<double> cachedCompleteAgainMs;
    std::vector<double> completeAfterEditMs;
    std::vector<double> cachedCompleteAfterEditMs;
    std::vector<double> unitFirstMs;
    std::vector<double> unitAfterEditMs;
    std::vector<double> unitRefreshMs;
    std::size_t filesWithErrors = 0;

    // Before anything else is parsed: what one completion unit adds to the process, then a second (another file's).
    {
        std::vector<std::unique_ptr<cpptools::CompletionSession>> units;
        out.beginArray("completionUnitMemory");
        for (std::size_t i = 0; i < 2 && i < sample.size(); ++i) {
            const std::string path = pathText(sample[i * (sample.size() / 2)]);
            bool ok = false;
            const std::string content = readFile(fs::u8path(path), ok);
            const std::vector<std::string> args = cpptools::compileFlagsFor(path).args;
            const MemoryUse before = memoryUse();
            units.push_back(std::make_unique<cpptools::CompletionSession>());
            if (ok && units.back()->refresh(path, content, args)) {
                units.back()->completeAt(content, content.size());
            }
            const MemoryUse after = memoryUse();
            out.beginObject();
            out.value("file", path);
            out.memory("before", before);
            out.memory("after", after);
            out.endObject();
            std::printf("clang: completion unit %zu (%s): working set %+.0f MB, private %+.0f MB\n", i + 1, path.c_str(),
                        toMb(after.workingSet) - toMb(before.workingSet), toMb(after.privateBytes) - toMb(before.privateBytes));
        }
        out.endArray();
    }

    out.beginArray("files");
    for (const fs::path& file : sample) {
        const std::string path = pathText(file);
        bool ok = false;
        const std::string content = readFile(file, ok);
        if (!ok) {
            continue;
        }
        cpptools::CompileFlags flags;
        const double lookup = timeMs([&]() { flags = cpptools::compileFlagsFor(path); });
        flagsMs.push_back(lookup);

        cpptools::Session session;
        cpptools::ParseResult parsed;
        const double first = timeMs([&]() { parsed = session.update(path, content, flags.args); });
        std::size_t errors = 0;
        for (const cpptools::Diagnostic& diagnostic : parsed.diagnostics) {
            if (diagnostic.fromMainFile && (diagnostic.severity == cpptools::Severity::Error ||
                                            diagnostic.severity == cpptools::Severity::Fatal)) {
                ++errors;
            }
        }
        if (errors != 0) {
            ++filesWithErrors;
        }

        std::vector<double> reparses;
        for (std::size_t k = 0; k < 5; ++k) {
            const std::string edited = content + "\n// bench edit " + std::to_string(k) + "\n";
            reparses.push_back(timeMs([&]() { session.update(path, edited, flags.args); }));
        }
        const double reparse = summarize(reparses).median;
        const bool reusedPreamble = session.reparseCount() >= 5;

        // Where to complete: just inside the largest function body.
        std::size_t offset = std::string::npos;
        std::size_t largest = 0;
        for (const cpptools::FunctionExtent& function : session.functionDefinitions()) {
            const std::size_t size = function.end > function.start ? function.end - function.start : 0;
            if (size > largest) {
                const std::size_t brace = content.find('{', function.start);
                if (brace != std::string::npos && brace < function.end) {
                    largest = size;
                    offset = brace + 1;
                }
            }
        }
        // No function body found (macro-heavy code such as gtest's TEST() or asmjit hides them): complete at the end of
        // the file instead, at namespace scope.
        std::string completionPoint = "function body";
        if (offset == std::string::npos) {
            offset = content.size();
            completionPoint = "end of file";
        }
        // (functionDefinitions() is in the text update() saw last: `content` with a comment line after it.)
        const double preamble = timeMs([&]() { session.update(path, "#include <cstddef>\n" + content, flags.args); });

        CompletionRun plain;
        CompletionRun cached;
        if (offset != std::string::npos) {
            plain = completeAt(path, content, flags.args, offset, sessionParseOptions());
            cached = completeAt(path, content, flags.args, offset,
                                sessionParseOptions() | CXTranslationUnit_CacheCompletionResults);
        }

        const UnitRun unit = completeInUnit(path, content, flags.args, offset);

        firstMs.push_back(first);
        reparseMs.push_back(reparse);
        preambleMs.push_back(preamble);
        if (plain.done) {
            completeFirstMs.push_back(plain.firstMs);
            completeAgainMs.push_back(plain.againMs);
            completeAfterEditMs.push_back(plain.afterEditMs);
        }
        if (cached.done) {
            cachedParseMs.push_back(cached.parseMs);
            cachedReparseMs.push_back(cached.reparseMs);
            cachedCompleteFirstMs.push_back(cached.firstMs);
            cachedCompleteAgainMs.push_back(cached.againMs);
            cachedCompleteAfterEditMs.push_back(cached.afterEditMs);
        }

        if (unit.done) {
            unitFirstMs.push_back(unit.firstMs);
            unitAfterEditMs.push_back(summarize(unit.afterEditMs).median);
            unitRefreshMs.push_back(unit.refreshMs);
        }

        out.beginObject();
        out.value("file", path);
        out.value("kb", static_cast<double>(content.size()) / 1024.0);
        out.value("flagsFromProject", flags.fromProject());
        out.value("flagsLookupMs", lookup);
        out.value("firstParseMs", first);
        out.value("reparseMs", reparse);
        out.value("reparseReusedSession", reusedPreamble);
        out.value("includeEditReparseMs", preamble);
        out.value("mainFileErrors", errors);
        out.value("completionPoint", completionPoint);
        writeCompletion(out, "completion", plain);
        writeCompletion(out, "completionWithCache", cached);
        out.beginObject("completionUnit");
        out.value("done", unit.done);
        out.value("parseMs", unit.parseMs);
        out.value("firstCompletionMs", unit.firstMs);
        out.value("afterEditMs", summarize(unit.afterEditMs).median);
        out.value("refreshMs", unit.refreshMs);
        out.value("results", unit.results);
        out.endObject();
        out.memory("memoryAfter", memoryUse());
        out.endObject();

        std::printf("clang: %s: parse %.0f ms, reparse %.0f ms, include edit %.0f ms, complete %.0f/%.0f ms (%zu results), "
                    "cached complete %.0f/%.0f ms, after an edit %.0f ms%s\n",
                    pathText(file.filename()).c_str(), first, reparse, preamble, plain.firstMs, plain.againMs,
                    plain.results, cached.firstMs, cached.againMs, cached.afterEditMs,
                    errors != 0 ? "  [errors: check the flags]" : "");
    }
    out.endArray();

    out.beginObject("summary");
    out.value("translationUnits", all.size());
    out.value("timed", firstMs.size());
    out.value("filesWithErrors", filesWithErrors);
    out.stats("flagsLookupMs", summarize(flagsMs));
    out.stats("firstParseMs", summarize(firstMs));
    out.stats("reparseMs", summarize(reparseMs));
    out.stats("includeEditReparseMs", summarize(preambleMs));
    out.stats("completionFirstMs", summarize(completeFirstMs));
    out.stats("completionNextMs", summarize(completeAgainMs));
    out.stats("cachedParseMs", summarize(cachedParseMs));
    out.stats("cachedReparseMs", summarize(cachedReparseMs));
    out.stats("cachedCompletionFirstMs", summarize(cachedCompleteFirstMs));
    out.stats("cachedCompletionNextMs", summarize(cachedCompleteAgainMs));
    out.stats("completionAfterEditMs", summarize(completeAfterEditMs));
    out.stats("cachedCompletionAfterEditMs", summarize(cachedCompleteAfterEditMs));
    out.stats("completionUnitFirstMs", summarize(unitFirstMs));
    out.stats("completionUnitAfterEditMs", summarize(unitAfterEditMs));
    out.stats("completionUnitRefreshMs", summarize(unitRefreshMs));
    out.memory("memory", memoryUse());
    out.endObject();
    out.endObject();
    const Stats unitFirst = summarize(unitFirstMs);
    const Stats unitAfterEdit = summarize(unitAfterEditMs);
    const Stats unitRefresh = summarize(unitRefreshMs);
    std::printf("clang: completion unit: first median %.0f ms (p95 %.0f), after an edit %.0f ms (p95 %.0f), refresh %.0f ms (p95 %.0f)\n",
                unitFirst.median, unitFirst.p95, unitAfterEdit.median, unitAfterEdit.p95, unitRefresh.median, unitRefresh.p95);

    const Stats parse = summarize(firstMs);
    const Stats reparse = summarize(reparseMs);
    const Stats complete = summarize(completeAgainMs);
    const Stats cachedComplete = summarize(cachedCompleteAgainMs);
    const Stats cachedAfterEdit = summarize(cachedCompleteAfterEditMs);
    std::printf("clang: parse median %.0f ms (p95 %.0f); reparse median %.0f ms (p95 %.0f); completion median %.0f ms "
                "(p95 %.0f), with cache %.0f ms (p95 %.0f), with cache after an edit %.0f ms (p95 %.0f); %zu of %zu files had "
                "errors\n",
                parse.median, parse.p95, reparse.median, reparse.p95, complete.median, complete.p95,
                cachedComplete.median, cachedComplete.p95, cachedAfterEdit.median, cachedAfterEdit.p95, filesWithErrors,
                firstMs.size());
}

} // namespace bench
