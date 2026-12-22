// Project index phase: building the index the explorer and class view read (cpptools::ProjectIndex), its memory, its
// cache file, and the two queries the planned features lean on most (symbol search, find references).

#include "bench_phases.h"

#include <cpptools/compileflags.h>
#include <cpptools/projectindex.h>

#include <atomic>
#include <cstdio>
#include <iostream>

namespace bench {

namespace {

namespace fs = std::filesystem;

std::vector<std::string> pathTexts(const std::vector<fs::path>& paths) {
    std::vector<std::string> texts;
    texts.reserve(paths.size());
    for (const fs::path& path : paths) {
        texts.push_back(pathText(path));
    }
    return texts;
}

} // namespace

void runIndexPhase(const Options& options, Json& out) {
    std::string error;
    const std::vector<fs::path> all = compileDatabaseFiles(options, error);
    out.beginObject("index");
    if (all.empty()) {
        out.value("error", error);
        out.endObject();
        std::cout << "index: " << error << "\n";
        return;
    }
    cpptools::setProjectCompileDatabase(pathText(options.source), pathText(options.build));
    const std::vector<std::string> files = pathTexts(spreadSample(all, options.indexLimit));
    std::cout << "index: " << all.size() << " translation units, indexing " << files.size() << "\n";

    const MemoryUse before = memoryUse();
    cpptools::ProjectIndex index;
    index.setRoots({ pathText(options.source) });

    // Cold: nothing indexed yet.
    auto lastReport = std::chrono::steady_clock::now();
    const auto progress = [&](const cpptools::IndexProgress& p) {
        if (msSince(lastReport) > 5000.0) {
            lastReport = std::chrono::steady_clock::now();
            std::printf("index: %zu / %zu (%zu failed)\n", p.done, p.total, p.failed);
            std::fflush(stdout);
        }
        return true;
    };
    cpptools::IndexProgress cold;
    const double coldMs = timeMs([&]() { cold = index.indexFiles(files, progress, options.threads); });
    const MemoryUse afterCold = memoryUse();

    // The cache: save, then load into a new index, then a warm run over it (every file up to date).
    const fs::path cache = fs::temp_directory_path() / ("cpptools_bench_index_" + options.label + ".bin");
    bool saved = false;
    const double saveMs = timeMs([&]() { saved = index.save(pathText(cache)); });
    std::error_code ec;
    const std::uintmax_t cacheBytes = saved ? fs::file_size(cache, ec) : 0;

    cpptools::ProjectIndex reloaded;
    reloaded.setRoots({ pathText(options.source) });
    bool loaded = false;
    const double loadMs = timeMs([&]() { loaded = reloaded.load(pathText(cache)); });
    cpptools::IndexProgress warm;
    const double warmMs = timeMs([&]() { warm = reloaded.indexFiles(files, {}, options.threads); });

    // Queries.
    std::vector<cpptools::IndexedSymbol> found;
    const double searchMs = timeMs([&]() { found = index.findSymbols("get", 100); });
    std::vector<cpptools::IndexedSymbol> classes;
    const double classesMs = timeMs([&]() { classes = index.findClasses(); });
    // References to the most-referenced class among the first hundred: the busy case.
    std::string busiest;
    std::size_t busiestCount = 0;
    for (std::size_t i = 0; i < classes.size() && i < 100; ++i) {
        const std::size_t count = index.referenceCount(classes[i].usr);
        if (count > busiestCount) {
            busiestCount = count;
            busiest = classes[i].usr;
        }
    }
    std::size_t references = 0;
    const double referencesMs = timeMs([&]() { references = index.referencesTo(busiest).size(); });

    fs::remove(cache, ec);

    out.value("translationUnits", all.size());
    out.value("indexed", files.size());
    out.value("threads", static_cast<std::size_t>(options.threads));
    out.value("coldMs", coldMs);
    out.value("coldFilesPerSecond", coldMs > 0.0 ? static_cast<double>(cold.parsed) / (coldMs / 1000.0) : 0.0);
    out.value("parsed", cold.parsed);
    out.value("failed", cold.failed);
    out.value("filesInIndex", index.fileCount());
    out.memory("memoryBefore", before);
    out.memory("memoryAfterCold", afterCold);
    out.value("cacheSaved", saved);
    out.value("cacheMB", static_cast<double>(cacheBytes) / (1024.0 * 1024.0));
    out.value("saveMs", saveMs);
    out.value("cacheLoaded", loaded);
    out.value("loadMs", loadMs);
    out.value("warmMs", warmMs);
    out.value("warmSkipped", warm.skipped);
    out.value("warmParsed", warm.parsed);
    out.value("findSymbolsMs", searchMs);
    out.value("findSymbolsResults", found.size());
    out.value("findClassesMs", classesMs);
    out.value("classes", classes.size());
    out.value("referencesToBusiestClassMs", referencesMs);
    out.value("referencesToBusiestClass", references);
    out.memory("memoryEnd", memoryUse());
    out.endObject();

    std::printf("index: %zu files cold in %.1f s (%.1f files/s, %zu failed), %zu files in the index; working set %.0f MB "
                "(peak %.0f MB); cache %.1f MB, save %.0f ms, load %.0f ms; warm run %.0f ms (%zu reparsed); "
                "findSymbols %.1f ms, referencesTo %.1f ms (%zu refs)\n",
                files.size(), coldMs / 1000.0, coldMs > 0.0 ? static_cast<double>(cold.parsed) / (coldMs / 1000.0) : 0.0,
                cold.failed, index.fileCount(), static_cast<double>(afterCold.workingSet) / (1024.0 * 1024.0),
                static_cast<double>(afterCold.peakWorkingSet) / (1024.0 * 1024.0),
                static_cast<double>(cacheBytes) / (1024.0 * 1024.0), saveMs, loadMs, warmMs, warm.parsed, searchMs,
                referencesMs, references);
}

} // namespace bench
