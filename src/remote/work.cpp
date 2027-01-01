#include "remote/work.h"

#include <initializer_list>
#include <vector>

namespace remote {

namespace {

constexpr std::size_t kMaxName = 100;
constexpr std::size_t kSumDigits = 64;

bool plain(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

std::string lower(std::string text) {
    for (char& c : text) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return text;
}

bool startsOrEnds(const std::string& name, std::initializer_list<const char*> starts, std::initializer_list<const char*> ends) {
    for (const char* start : starts) {
        if (name.rfind(start, 0) == 0) {
            return true;
        }
    }
    for (const char* end : ends) {
        const std::string tail = end;
        if (name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0) {
            return true;
        }
    }
    return false;
}

bool under(const std::string& path, const std::string& folder) {
    return path == folder || path.rfind(folder + "/", 0) == 0;
}

// The entry at `at` in `count` parts with a space between them; the last one may have spaces itself.
bool partsAt(const std::string& list, std::size_t& at, std::size_t count, std::vector<std::string>& parts) {
    const std::size_t end = list.find('\0', at);
    if (end == std::string::npos) {
        return false;
    }
    for (std::size_t from = at; parts.size() < count;) {
        const std::size_t space = parts.size() + 1 == count ? end : list.find(' ', from);
        if (space == std::string::npos || space > end || (space == from && parts.size() + 1 < count)) {
            return false;
        }
        parts.push_back(list.substr(from, space - from));
        from = space + 1;
    }
    at = end + 1;
    return true;
}

bool numberOf(const std::string& text, std::size_t& number) {
    constexpr std::size_t kMaxDigits = 15;
    if (text.empty() || text.size() > kMaxDigits || text.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    number = 0;
    for (const char c : text) {
        number = number * 10 + static_cast<std::size_t>(c - '0');
    }
    return true;
}

bool stampLike(const std::string& text) {
    constexpr std::size_t kMaxStamp = 100;
    return !text.empty() && text.size() <= kMaxStamp && text.find_first_not_of("0123456789-") == std::string::npos;
}

bool sumLike(const std::string& text) {
    return text.size() == kSumDigits && text.find_first_not_of("0123456789abcdef") == std::string::npos;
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

bool leftOutFolder(const std::string& name) {
    const std::string n = lower(name);
    return n[0] == '.' || n == "build" || n == "out" || n == "bin" || n == "obj" || n == "node_modules" || n == "__pycache__" || n == "debug" || n == "release" || n == "x64";
}

bool leftOutFile(const std::string& name) {
    return startsOrEnds(lower(name), {".env", "id_rsa", "id_dsa", "id_ecdsa", "id_ed25519", "credentials"},
                        {".pem", ".pfx", ".p12", ".key", ".ppk", ".kdbx", ".obj", ".pdb", ".ilk", ".lib", ".exe", ".dll", ".o", ".a", ".so"});
}

std::string folderRefusal(const std::string& path, const std::string& home) {
    if (path.size() < 2 || path[0] != '/' || !safeRelative(path.substr(1)) || home.empty() || home[0] != '/') {
        return "it is no folder that can be opened";
    }
    if (under(home, path)) {
        return path == home ? "it is the home folder itself" : "the home folder is in it";
    }
    for (const char* own : {"/.codetools", "/.ssh", "/.gnupg"}) {
        if (under(path, (home == "/" ? std::string() : home) + own)) {
            return "it is not a project's folder";
        }
    }
    const std::string inside = path + "/";
    if (inside.find("/.git/") != std::string::npos) {
        return "it is inside a git repository's own data";
    }
    // /run/media: where a desktop puts a USB disk.
    for (const char* system : {"/bin", "/boot", "/dev", "/etc", "/lib", "/lib32", "/lib64", "/libx32", "/proc", "/run", "/sbin", "/sys", "/usr",
                               "/System", "/Library", "/Applications", "/private/etc"}) {
        if (under(path, system) && !(path.rfind("/run/media/", 0) == 0)) {
            return "it belongs to the system";
        }
    }
    for (const char* shared : {"/tmp", "/var", "/opt", "/srv", "/mnt", "/media", "/home", "/Users", "/Volumes", "/private", "/private/var", "/private/tmp"}) {
        if (path == shared) {
            return "it belongs to the system";
        }
    }
    return {};
}

bool safeInFolder(const std::string& path) {
    if (!safeRelative(path)) {
        return false;
    }
    const std::string all = "/" + lower(path) + "/";   // a Mac takes .GIT for .git
    return all.find("/.git/") == std::string::npos && all.find("/.codetools/") == std::string::npos;
}

std::string Listed::text() const {
    return std::string(1, static_cast<char>(kind)) + " " + std::to_string(size) + " " + stamp + " " + path + '\0';
}

bool Listed::read(const std::string& list, std::size_t& at, Listed& out) {
    std::vector<std::string> parts;
    if (!partsAt(list, at, 4, parts) || parts[0].size() != 1 || std::string("fxlm-").find(parts[0]) == std::string::npos || !numberOf(parts[1], out.size)) {
        return false;
    }
    out.kind = static_cast<Kind>(parts[0][0]);
    out.stamp = parts[2];
    out.path = parts[3];
    return stampLike(out.stamp) && safeRelative(out.path);
}

std::string Fetched::text() const {
    if (!error.empty()) {
        return "! " + std::to_string(at) + " " + error.substr(0, kMaxText / 2) + '\0';
    }
    return std::string(executable ? "x " : "- ") + std::to_string(at) + " " + std::to_string(size) + " " + stamp + " " + sum + '\0';
}

bool Fetched::read(const std::string& list, std::size_t& at, Fetched& out) {
    std::vector<std::string> parts;
    out = Fetched();
    if (list.compare(at, 2, "! ") == 0) {
        if (!partsAt(list, at, 3, parts) || !numberOf(parts[1], out.at)) {
            return false;
        }
        out.error = parts[2];
        return !out.error.empty();
    }
    if (!partsAt(list, at, 5, parts) || (parts[0] != "x" && parts[0] != "-") || !numberOf(parts[1], out.at) || !numberOf(parts[2], out.size)) {
        return false;
    }
    out.executable = parts[0] == "x";
    out.stamp = parts[3];
    out.sum = parts[4];
    return stampLike(out.stamp) && sumLike(out.sum);
}

} // namespace remote
