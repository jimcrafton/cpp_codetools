#include "remote/work.h"

namespace remote {

namespace {

constexpr std::size_t kMaxName = 100;
constexpr std::size_t kSumDigits = 64;

bool plain(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

} // namespace

bool safeName(const std::string& name) {
    if (name.empty() || name.size() > kMaxName || name[0] == '.' || name[0] == '-') {
        return false;
    }
    for (const char c : name) {
        if (!plain(c)) {
            return false;
        }
    }
    return true;
}

std::string nameFrom(const std::string& text) {
    std::string name;
    for (const char c : text) {
        if (name.size() < kMaxName / 2) {
            name += plain(c) ? c : '_';
        }
    }
    if (name.empty() || name[0] == '.' || name[0] == '-') {
        name = "_" + name;
    }
    return name;
}

bool safeRelative(const std::string& path) {
    if (path.empty() || path.size() > kMaxPathBytes || path.find('\0') != std::string::npos) {
        return false;
    }
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = path.find('/', at) == std::string::npos ? path.size() : path.find('/', at);
        const std::string part = path.substr(at, end - at);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        at = end + 1;
    }
    return true;
}

std::string Wanted::text() const {
    return std::string(executable ? "x " : "- ") + sum + " " + std::to_string(size) + " " + path + '\0';
}

bool Wanted::read(const std::string& list, std::size_t& at, Wanted& out) {
    const std::size_t end = list.find('\0', at);
    if (end == std::string::npos) {
        return false;
    }
    const std::string entry = list.substr(at, end - at);
    const std::size_t digits = 2 + kSumDigits + 1;
    const std::size_t space = entry.size() > digits ? entry.find(' ', digits) : std::string::npos;
    if (space == std::string::npos || space == digits || space - digits > 15 || (entry[0] != 'x' && entry[0] != '-') || entry[1] != ' ' || entry[digits - 1] != ' ') {
        return false;
    }
    out.executable = entry[0] == 'x';
    out.sum = entry.substr(2, kSumDigits);
    out.size = 0;
    for (std::size_t i = digits; i < space; ++i) {
        if (entry[i] < '0' || entry[i] > '9') {
            return false;
        }
        out.size = out.size * 10 + static_cast<std::size_t>(entry[i] - '0');
    }
    out.path = entry.substr(space + 1);
    at = end + 1;
    return out.sum.find_first_not_of("0123456789abcdef") == std::string::npos && safeRelative(out.path);
}

} // namespace remote
