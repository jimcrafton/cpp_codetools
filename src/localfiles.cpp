#include "cpptools/localfiles.h"

#include "cpptools/log.h"

#include <paths/paths.h>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace cpptools {

namespace {

namespace fs = std::filesystem;
using paths::CheckedPath;
using paths::PathKind;

constexpr unsigned long long kAwayKeptMs = 5000;   // an index asks about the same -I for every file

std::string backslashed(std::string text) {
    std::replace(text.begin(), text.end(), '/', '\\');
    return text;
}

bool isSlash(char c) {
    return c == '/' || c == '\\';
}

bool startsWith(const std::string& text, const char* prefix) {
    return text.rfind(prefix, 0) == 0;
}

// "Q:\" or "\\server\share\" of a path that isn't on this computer; "" of one that is.
std::string rootElsewhere(const std::string& path) {
    const CheckedPath checked = CheckedPath::check(fs::u8path(path).wstring());
    if (checked.kind() != PathKind::RemoteDrive && checked.kind() != PathKind::Unc) {
        return std::string();
    }
    const std::string text = backslashed(path);
    if (text.size() > 2 && text[1] == ':') {
        return text.substr(0, 2) + "\\";
    }
    if (!startsWith(text, "\\\\")) {
        return std::string();
    }
    const std::size_t share = text.find('\\', 2);
    const std::size_t end = share == std::string::npos ? share : text.find('\\', share + 1);
    return end == std::string::npos ? std::string() : text.substr(0, end + 1);
}

// Where a flag's path starts; npos: it has none this looks at. Known spellings first, then "=", then a pair of slashes with
// nothing path-like before it (-foo//server/x).
std::size_t pathIn(const std::string& arg) {
    static const char* const kJoined[] = { "/external:I", "-external:I", "-idirafter", "-isystem", "-include", "-iquote", "-isysroot",
                                           "-imsvc", "/imsvc", "/FI", "-FI", "-I", "/I", "-F", "-B", "-L" };
    if (arg.size() > 1 && std::isalpha(static_cast<unsigned char>(arg[0])) != 0 && arg[1] == ':') {
        return 0;
    }
    if (arg.size() > 1 && isSlash(arg[0]) && isSlash(arg[1])) {
        return 0;
    }
    for (const char* option : kJoined) {
        if (startsWith(arg, option)) {
            return std::string(option).size();
        }
    }
    if (arg.empty() || (arg[0] != '-' && arg[0] != '/' && arg[0] != '@')) {
        return std::string::npos;
    }
    for (std::size_t i = 1; i < arg.size(); ++i) {
        if (arg[i] == '=') {
            return i + 1;
        }
        if (isSlash(arg[i]) && i + 1 < arg.size() && isSlash(arg[i + 1])) {
            return i;
        }
        if (isSlash(arg[i])) {
            break;
        }
    }
    return std::string::npos;
}

std::string quoted(const std::string& text) {
    std::string out = "'";
    for (const char c : text) {
        out += c == '\'' ? "''" : std::string(1, c);
    }
    return out + "'";
}

std::string remap(const std::string& name, const std::string& contents) {
    return "{'type':'directory-remap','name':" + quoted(name) + ",'external-contents':" + quoted(contents) + "}";
}

} // namespace

LocalFiles& LocalFiles::instance() {
    static LocalFiles files;
    return files;
}

LocalFiles::~LocalFiles() {
    std::error_code ignored;
    for (const auto& overlay : overlays_) {
        fs::remove(fs::u8path(overlay.second), ignored);
    }
}

void LocalFiles::setRoots(std::vector<std::string> roots) {
    std::lock_guard<std::mutex> lock(mutex_);
    roots_ = std::move(roots);
    rootsRead_ = false;
}

void LocalFiles::findLinks() {
    links_.clear();
    away_.clear();
    rootsRead_ = true;
    std::vector<std::wstring> folders;
    for (const std::string& root : roots_) {
        const std::wstring folder = fs::u8path(root).make_preferred().wstring();
        if (CheckedPath::check(folder).isLocal()) {
            folders.push_back(folder);
        }
    }
    while (!folders.empty()) {
        const std::wstring folder = std::move(folders.back());
        folders.pop_back();
        WIN32_FIND_DATAW found{};
        const HANDLE search = ::FindFirstFileExW((folder + L"\\*").c_str(), FindExInfoBasic, &found, FindExSearchNameMatch, nullptr,
                                                 FIND_FIRST_EX_LARGE_FETCH);
        if (search == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            const std::wstring name = found.cFileName;
            if (name == L"." || name == L"..") {
                continue;
            }
            const std::wstring path = folder + L"\\" + name;
            const bool link = (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                              (found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
            if (link) {
                if (!CheckedPath::check(path).isLocal()) {
                    links_.push_back(fs::path(path).u8string());
                }
            }
            else if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                folders.push_back(path);
            }
        } while (::FindNextFileW(search, &found) != 0);
        ::FindClose(search);
    }
    for (const std::string& link : links_) {
        log(Severity::Warning, "C++ parses don't follow " + link + ": it leads off this computer");
    }
}

bool LocalFiles::leadsAway(const std::string& path, const std::string& ownRoot) {
    const std::string text = backslashed(path);
    if (!ownRoot.empty() && text.size() >= ownRoot.size() && _strnicmp(text.c_str(), ownRoot.c_str(), ownRoot.size()) == 0) {
        return false;
    }
    const unsigned long long now = ::GetTickCount64();
    if (now - awaySince_ > kAwayKeptMs) {
        away_.clear();
        awaySince_ = now;
    }
    const auto known = away_.find(text);
    if (known != away_.end()) {
        return known->second;
    }
    const PathKind kind = CheckedPath::check(fs::u8path(text).wstring()).kind();
    const bool away = kind != PathKind::LocalDrive && kind != PathKind::Relative && kind != PathKind::Empty;
    away_[text] = away;
    return away;
}

std::string LocalFiles::overlayFor(const std::string& ownRoot) {
    const fs::path folder = fs::temp_directory_path();
    std::string entries;
    const auto add = [&entries](const std::string& entry) { entries += (entries.empty() ? "" : ",\n") + entry; };
    // The first entry that covers a path decides: a link is sent to a folder that isn't there.
    for (const std::string& link : links_) {
        add(remap(link, (folder / "codetools-no-such-folder").u8string()));
    }
    const DWORD drives = ::GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        const std::string drive = std::string(1, static_cast<char>('A' + i)) + ":\\";
        if ((drives & (1u << i)) != 0 && CheckedPath::check(fs::u8path(drive).wstring()).isLocal()) {
            add(remap(drive, drive));
        }
    }
    if (!ownRoot.empty()) {
        add(remap(ownRoot, ownRoot));
    }
    const std::string text = "{'version':0,'case-sensitive':'false','use-external-names':'false','fallthrough':'false','roots':[\n" + entries + "]}\n";
    const auto known = overlays_.find(text);
    std::error_code ignored;
    if (known != overlays_.end() && fs::exists(fs::u8path(known->second), ignored)) {
        return known->second;
    }
    const fs::path file = folder / ("codetools-local-files-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(overlays_.size()) + ".yaml");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    if (!out) {
        throw std::runtime_error("LocalFiles::overlayFor: can't write " + file.u8string());
    }
    overlays_[text] = file.u8string();
    return file.u8string();
}

std::vector<std::string> LocalFiles::guard(const std::string& path, const std::vector<std::string>& args) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!rootsRead_) {
        findLinks();
    }
    const std::string ownRoot = rootElsewhere(path);
    std::vector<std::string> out;
    out.reserve(args.size() + 4);
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& arg = args[i];
        const bool define = startsWith(arg, "-D") || startsWith(arg, "/D") || startsWith(arg, "-U") || startsWith(arg, "/U");
        const bool definesNext = !out.empty() && (out.back() == "-D" || out.back() == "/D" || out.back() == "-U" || out.back() == "/U");
        if (define || definesNext) {
            out.push_back(arg);
            continue;
        }
        const bool overlay = arg.find("vfsoverlay") != std::string::npos;   // the folder's own could name any place
        const std::size_t at = overlay ? 0 : pathIn(arg);
        if (!overlay && (at == std::string::npos || !leadsAway(arg.substr(at), ownRoot))) {
            out.push_back(arg);
            continue;
        }
        std::string dropped = arg;
        if (overlay) {
            if (arg.find('=') == std::string::npos && (arg == "-ivfsoverlay" || arg == "--vfsoverlay" || arg == "-vfsoverlay") && i + 1 < args.size()) {
                dropped += " " + args[++i];
            }
        }
        else if (at == 0 && !out.empty() && out.back()[0] == '-' && out.back() != "--") {   // "-isystem //server/x"
            dropped = out.back() + " " + arg;
            out.pop_back();
        }
        if (!said_[dropped]) {
            said_[dropped] = true;
            log(Severity::Warning, "Left out of C++ parses: " + dropped + (overlay ? "" : " (it leads off this computer)"));
        }
    }
    if (!startsWith(ownRoot, "\\\\")) {   // clang's overlay can't hold a share for both ways its path is written
        out.insert(out.end(), { "-Xclang", "-ivfsoverlay", "-Xclang", overlayFor(ownRoot) });
    }
    return out;
}

} // namespace cpptools
