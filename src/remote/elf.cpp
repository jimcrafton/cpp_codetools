#include "remote/elf.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

namespace remote {

namespace {

constexpr std::uint32_t kLoad = 1;
constexpr std::uint32_t kDynamic = 2;
constexpr std::uint32_t kInterpreter = 3;
constexpr std::uint64_t kStrings = 5;
constexpr std::uint64_t kStringsSize = 10;
constexpr std::uint64_t kVersionsNeeded = 0x6ffffffe;
constexpr std::uint64_t kVersionsNeededCount = 0x6fffffff;
constexpr std::size_t kMaxEntries = 10000;
constexpr std::size_t kMaxScripts = 1u << 20;
constexpr std::size_t kMaxFile = std::size_t(1) << 30;

struct Bytes {
    std::string data;
    bool bad = false;

    std::uint64_t at(std::uint64_t offset, std::size_t size) {
        if (offset > data.size() || size > data.size() - offset) {
            bad = true;
            return 0;
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < size; ++i) {
            value |= static_cast<std::uint64_t>(static_cast<unsigned char>(data[static_cast<std::size_t>(offset) + i])) << (8 * i);
        }
        return value;
    }
    std::string text(std::uint64_t offset) {
        const std::size_t end = offset < data.size() ? data.find('\0', static_cast<std::size_t>(offset)) : std::string::npos;
        if (end == std::string::npos) {
            bad = true;
            return {};
        }
        return data.substr(static_cast<std::size_t>(offset), end - static_cast<std::size_t>(offset));
    }
};

// "2.34" as {2, 34}; {0, 0} for anything else.
std::pair<int, int> version(const std::string& text) {
    const std::size_t dot = text.find('.');
    if (dot == std::string::npos || dot == 0 || text.size() > 12 || text.find_first_not_of("0123456789.") != std::string::npos) {
        return {0, 0};
    }
    return {std::atoi(text.c_str()), std::atoi(text.c_str() + dot + 1)};
}

struct Segment {
    std::uint32_t type = 0;
    std::uint64_t offset = 0;
    std::uint64_t address = 0;
    std::uint64_t size = 0;
};

// The section .debug_gdb_scripts is a list of entries: a 4 for Python, a name, a line end, the script, a 0.
std::string bobScriptIn(Bytes bytes) {
    static const std::string kStart = "\x04gdb.inlined-script.bobDebug\n";
    const std::uint64_t table = bytes.at(40, 8);
    const std::uint64_t entrySize = bytes.at(58, 2);
    const std::uint64_t count = bytes.at(60, 2);
    const std::uint64_t names = bytes.at(table + bytes.at(62, 2) * entrySize + 24, 8);
    for (std::uint64_t i = 0; i < count && !bytes.bad; ++i) {
        const std::uint64_t at = table + i * entrySize;
        if (bytes.text(names + bytes.at(at, 4)) != ".debug_gdb_scripts" || bytes.bad) {
            continue;
        }
        const std::uint64_t offset = bytes.at(at + 24, 8);
        const std::uint64_t size = bytes.at(at + 32, 8);
        if (bytes.bad || size > kMaxScripts || offset > bytes.data.size() || size > bytes.data.size() - offset) {
            return {};
        }
        const std::string all = bytes.data.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(size));
        for (std::size_t from = 0, end = 0; (end = all.find('\0', from)) != std::string::npos; from = end + 1) {
            if (all.compare(from, kStart.size(), kStart) == 0) {
                return all.substr(from + kStart.size(), end - from - kStart.size());
            }
        }
        return {};
    }
    return {};
}

} // namespace

std::optional<Program> readProgram(const std::filesystem::path& file) {
    std::error_code ec;
    const std::uintmax_t length = std::filesystem::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    char start[4] = {};
    if (ec || length > kMaxFile || !in.read(start, 4) || std::string(start, 4) != "\x7f" "ELF") {
        return std::nullopt;
    }
    in.seekg(0);
    Bytes bytes;
    bytes.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    const std::uint64_t kind = bytes.at(16, 2);
    if (bytes.at(4, 1) != 2 || bytes.at(5, 1) != 1 || (kind != 2 && kind != 3)) {   // 64 bits, low byte first, a program or a position-independent one
        return std::nullopt;
    }
    Program program;
    switch (bytes.at(18, 2)) {
    case 62: program.machine = "x86_64"; break;
    case 183: program.machine = "aarch64"; break;
    case 243: program.machine = "riscv64"; break;
    default: program.machine = "another CPU"; break;
    }
    const std::uint64_t table = bytes.at(32, 8);
    const std::uint64_t entrySize = bytes.at(54, 2);
    const std::uint64_t count = bytes.at(56, 2);
    std::vector<Segment> segments;
    for (std::uint64_t i = 0; i < count && !bytes.bad; ++i) {
        const std::uint64_t at = table + i * entrySize;
        segments.push_back({static_cast<std::uint32_t>(bytes.at(at, 4)), bytes.at(at + 8, 8), bytes.at(at + 16, 8), bytes.at(at + 32, 8)});
    }
    const auto offsetOf = [&segments, &bytes](std::uint64_t address) -> std::uint64_t {
        for (const Segment& s : segments) {
            if (s.type == kLoad && address >= s.address && address - s.address < s.size) {
                return s.offset + (address - s.address);
            }
        }
        bytes.bad = true;
        return 0;
    };
    std::uint64_t strings = 0;
    std::uint64_t needed = 0;
    std::uint64_t neededCount = 0;
    for (const Segment& s : segments) {
        if (s.type == kInterpreter) {
            program.interpreter = bytes.text(s.offset);
        } else if (s.type == kDynamic) {
            for (std::uint64_t at = s.offset; at < s.offset + s.size && !bytes.bad; at += 16) {
                const std::uint64_t tag = bytes.at(at, 8);
                const std::uint64_t value = bytes.at(at + 8, 8);
                if (tag == 0) {
                    break;
                }
                strings = tag == kStrings ? value : strings;
                needed = tag == kVersionsNeeded ? value : needed;
                neededCount = tag == kVersionsNeededCount ? value : neededCount;
            }
        }
    }
    if (needed != 0 && strings != 0 && !bytes.bad) {
        const std::uint64_t names = offsetOf(strings);
        std::uint64_t library = offsetOf(needed);
        std::size_t seen = 0;
        for (std::uint64_t i = 0; i < neededCount && !bytes.bad && ++seen < kMaxEntries; ++i) {
            std::uint64_t one = library + bytes.at(library + 8, 4);
            for (std::uint64_t k = 0, all = bytes.at(library + 2, 2); k < all && !bytes.bad && ++seen < kMaxEntries; ++k) {
                const std::string name = bytes.text(names + bytes.at(one + 8, 4));
                if (name.rfind("GLIBC_", 0) == 0 && version(name.substr(6)) > version(program.glibc)) {
                    program.glibc = name.substr(6);
                }
                one += bytes.at(one + 12, 4);
            }
            library += bytes.at(library + 12, 4);
        }
    }
    if (bytes.bad) {
        return std::nullopt;
    }
    program.bobScript = bobScriptIn(std::move(bytes));
    return program;
}

std::string recordedFolder(const std::filesystem::path& program, const std::filesystem::path& folder) {
    const std::string wanted = folder.generic_u8string();
    std::error_code ec;
    const std::uintmax_t length = std::filesystem::file_size(program, ec);
    if (ec || length > kMaxFile || wanted.empty()) {
        return wanted;
    }
    std::ifstream in(program, std::ios::binary);
    const std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto same = [&lower](char a, char b) { return lower(a) == lower(b); };
    std::string other;
    for (auto at = all.begin(); (at = std::search(at, all.end(), wanted.begin(), wanted.end(), same)) != all.end(); ++at) {
        const auto after = at + static_cast<std::ptrdiff_t>(wanted.size());
        if (after != all.end() && (*after == '/' || *after == '\0')) {
            const std::string found(at, after);
            if (found == wanted) {
                return wanted;
            }
            other = other.empty() ? found : other;
        }
    }
    return other.empty() ? wanted : other;
}

std::string cannotRun(const Program& program, const HostInfo& host) {
    if (host.system != "Linux") {
        return "it is a Linux program, and the host runs " + host.system;
    }
    const std::string machine = host.machine == "arm64" ? "aarch64" : host.machine;
    if (program.machine != machine) {
        return "it is made for " + program.machine + ", and the host is " + host.machine;
    }
    if (program.interpreter.empty()) {
        return {};
    }
    const std::string own = "glibc ";
    const bool glibc = host.libc.rfind(own, 0) == 0;
    const bool musl = program.interpreter.find("musl") != std::string::npos;
    if (musl == glibc) {
        return musl ? "it needs musl, and the host has " + host.libc : "it needs glibc" + (program.glibc.empty() ? "" : " " + program.glibc) + ", and the host has none";
    }
    if (glibc && version(program.glibc) > version(host.libc.substr(own.size()))) {
        return "it needs glibc " + program.glibc + " or later, and the host has " + host.libc.substr(own.size());
    }
    return {};
}

} // namespace remote
