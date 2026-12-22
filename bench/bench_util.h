#pragma once

// Shared pieces of the benchmarks: timing, statistics, process memory, file reading, and a small JSON writer for
// the results file. Standard library only, apart from the memory query (Win32 / Linux).

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace bench {

// Milliseconds since `start`, as a double.
double msSince(std::chrono::steady_clock::time_point start);

// Summary of a set of samples (milliseconds, or any unit).
struct Stats {
    std::size_t count = 0;
    double min = 0.0;
    double median = 0.0;
    double p95 = 0.0;
    double max = 0.0;
    double mean = 0.0;
    double total = 0.0;
};
Stats summarize(std::vector<double> samples);

// What the process holds now, and the most it has held (bytes). Zeros where the platform can't say.
struct MemoryUse {
    std::size_t workingSet = 0;
    std::size_t peakWorkingSet = 0;
    std::size_t privateBytes = 0;
};
MemoryUse memoryUse();

// The file's bytes; empty (and `ok` false) if it can't be read.
std::string readFile(const std::filesystem::path& path, bool& ok);

// UTF-8 to the wide strings lex works on (UTF-16 where wchar_t is 16 bits, UTF-32 elsewhere). Bad bytes become
// U+FFFD, as an editor would show them.
std::wstring utf8ToWide(const std::string& text);

// A path as UTF-8, forward slashes.
std::string pathText(const std::filesystem::path& path);

// Every file under `root` whose extension is in `extensions` (lower case, with the dot), skipping folders whose
// lower-case name is in `skipFolders`. Sorted.
std::vector<std::filesystem::path> listFiles(const std::filesystem::path& root, const std::vector<std::string>& extensions,
                                             const std::vector<std::string>& skipFolders);

// `count` items spread evenly over `items` (all of them when count is 0 or not smaller).
template <typename T>
std::vector<T> spreadSample(const std::vector<T>& items, std::size_t count) {
    if (count == 0 || count >= items.size()) {
        return items;
    }
    std::vector<T> picked;
    picked.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        picked.push_back(items[(i * items.size()) / count]);
    }
    return picked;
}

// Builds one JSON document. Keys and values are written in call order; the writer adds the commas.
class Json {
public:
    Json& beginObject(const std::string& key = std::string());
    Json& endObject();
    Json& beginArray(const std::string& key = std::string());
    Json& endArray();
    Json& value(const std::string& key, const std::string& text);
    Json& value(const std::string& key, const char* text);
    Json& value(const std::string& key, double number);
    Json& value(const std::string& key, std::size_t number);
    Json& value(const std::string& key, bool flag);
    Json& stats(const std::string& key, const Stats& stats);
    Json& memory(const std::string& key, const MemoryUse& memory);
    const std::string& text() const { return out_; }

private:
    void prefix(const std::string& key);
    static std::string quote(const std::string& text);

    std::string out_;
    std::vector<bool> first_;   // per open container: nothing written in it yet
};

// Wall time of one run of `work`, in milliseconds.
template <typename F>
double timeMs(F&& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return msSince(start);
}

} // namespace bench
