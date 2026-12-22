#include "bench_util.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace bench {

double msSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

Stats summarize(std::vector<double> samples) {
    Stats stats;
    stats.count = samples.size();
    if (samples.empty()) {
        return stats;
    }
    std::sort(samples.begin(), samples.end());
    stats.min = samples.front();
    stats.max = samples.back();
    for (double sample : samples) {
        stats.total += sample;
    }
    stats.mean = stats.total / static_cast<double>(samples.size());
    stats.median = samples[samples.size() / 2];
    std::size_t p95Index = (samples.size() * 95) / 100;
    if (p95Index >= samples.size()) {
        p95Index = samples.size() - 1;
    }
    stats.p95 = samples[p95Index];
    return stats;
}

MemoryUse memoryUse() {
    MemoryUse use;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters = {};
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                               sizeof(counters))) {
        use.workingSet = counters.WorkingSetSize;
        use.peakWorkingSet = counters.PeakWorkingSetSize;
        use.privateBytes = counters.PrivateUsage;
    }
#else
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        std::istringstream fields(line);
        std::string name;
        std::size_t kilobytes = 0;
        fields >> name >> kilobytes;
        if (name == "VmRSS:") {
            use.workingSet = kilobytes * 1024;
        } else if (name == "VmHWM:") {
            use.peakWorkingSet = kilobytes * 1024;
        } else if (name == "VmData:") {
            use.privateBytes = kilobytes * 1024;
        }
    }
#endif
    return use;
}

std::string readFile(const std::filesystem::path& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        ok = false;
        return std::string();
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ok = true;
    return text;
}

std::wstring utf8ToWide(const std::string& text) {
    std::wstring out;
    out.reserve(text.size());
    const std::size_t size = text.size();
    std::size_t i = 0;
    while (i < size) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::uint32_t code = 0xFFFD;
        std::size_t length = 1;
        if (lead < 0x80) {
            code = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        if (length > 1) {
            if (i + length > size) {
                length = 1;
            } else {
                code = lead & (0xFF >> (length + 1));
                for (std::size_t k = 1; k < length; ++k) {
                    const unsigned char next = static_cast<unsigned char>(text[i + k]);
                    if ((next & 0xC0) != 0x80) {
                        code = 0xFFFD;
                        length = 1;
                        break;
                    }
                    code = (code << 6) | (next & 0x3F);
                }
            }
        }
        if (sizeof(wchar_t) == 2 && code > 0xFFFF) {
            code -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (code >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (code & 0x3FF)));
        } else {
            out.push_back(static_cast<wchar_t>(code));
        }
        i += length;
    }
    return out;
}

std::string pathText(const std::filesystem::path& path) {
    std::string text = path.u8string();
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

namespace {

std::string lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

bool contains(const std::vector<std::string>& list, const std::string& item) {
    return std::find(list.begin(), list.end(), item) != list.end();
}

} // namespace

std::vector<std::filesystem::path> listFiles(const std::filesystem::path& root, const std::vector<std::string>& extensions,
                                             const std::vector<std::string>& skipFolders) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        const fs::directory_entry& entry = *it;
        std::error_code typeError;
        if (entry.is_directory(typeError)) {
            if (contains(skipFolders, lower(entry.path().filename().u8string()))) {
                it.disable_recursion_pending();
            }
        } else if (entry.is_regular_file(typeError)) {
            if (contains(extensions, lower(entry.path().extension().u8string()))) {
                files.push_back(entry.path());
            }
        }
        it.increment(ec);
    }
    std::sort(files.begin(), files.end());
    return files;
}

// --- Json -----------------------------------------------------------------------------------------------------------

std::string Json::quote(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (u < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(u));
            out += buffer;
        } else {
            out.push_back(c);
        }
    }
    out.push_back('"');
    return out;
}

void Json::prefix(const std::string& key) {
    if (!first_.empty()) {
        if (!first_.back()) {
            out_ += ",";
        }
        first_.back() = false;
        out_ += "\n" + std::string(first_.size() * 2, ' ');
    }
    if (!key.empty()) {
        out_ += quote(key) + ": ";
    }
}

Json& Json::beginObject(const std::string& key) {
    prefix(key);
    out_ += "{";
    first_.push_back(true);
    return *this;
}

Json& Json::endObject() {
    if (first_.empty()) {
        throw std::runtime_error("Json::endObject: nothing open");
    }
    first_.pop_back();
    out_ += "\n" + std::string(first_.size() * 2, ' ') + "}";
    return *this;
}

Json& Json::beginArray(const std::string& key) {
    prefix(key);
    out_ += "[";
    first_.push_back(true);
    return *this;
}

Json& Json::endArray() {
    if (first_.empty()) {
        throw std::runtime_error("Json::endArray: nothing open");
    }
    first_.pop_back();
    out_ += "\n" + std::string(first_.size() * 2, ' ') + "]";
    return *this;
}

Json& Json::value(const std::string& key, const std::string& text) {
    prefix(key);
    out_ += quote(text);
    return *this;
}

Json& Json::value(const std::string& key, const char* text) {
    return value(key, std::string(text));
}

Json& Json::value(const std::string& key, double number) {
    prefix(key);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.3f", number);
    out_ += buffer;
    return *this;
}

Json& Json::value(const std::string& key, std::size_t number) {
    prefix(key);
    out_ += std::to_string(number);
    return *this;
}

Json& Json::value(const std::string& key, bool flag) {
    prefix(key);
    out_ += flag ? "true" : "false";
    return *this;
}

Json& Json::stats(const std::string& key, const Stats& stats) {
    beginObject(key);
    value("count", stats.count);
    value("min", stats.min);
    value("median", stats.median);
    value("p95", stats.p95);
    value("max", stats.max);
    value("mean", stats.mean);
    value("total", stats.total);
    return endObject();
}

Json& Json::memory(const std::string& key, const MemoryUse& memory) {
    beginObject(key);
    value("workingSetMB", static_cast<double>(memory.workingSet) / (1024.0 * 1024.0));
    value("peakWorkingSetMB", static_cast<double>(memory.peakWorkingSet) / (1024.0 * 1024.0));
    value("privateMB", static_cast<double>(memory.privateBytes) / (1024.0 * 1024.0));
    return endObject();
}

} // namespace bench
