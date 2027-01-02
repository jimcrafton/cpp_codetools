// The work folders on a host: ~/.codetools/work/<work>/<area>. "src": a project's files as they were pushed; "run/<program>": a program built here,
// with its data files. And the user's own folders there that codetools works in (RH-6). Both sides check every name with these.
#pragma once

#include <cstddef>
#include <string>

namespace remote {

constexpr std::size_t kMaxPathBytes = 4096;
constexpr const char* kSourceArea = "src";
constexpr const char* kRunArea = "run/";
constexpr const char* kDebugArea = "debug/";

// One folder's or file's name of our own making: letters, digits and . _ - (not first a dot), at most 100.
bool safeName(const std::string& name);
// `text` as such a name.
std::string nameFrom(const std::string& text);
// A path that stays in its folder: parts with '/' between them, none empty, "." or "..".
bool safeRelative(const std::string& path);

// One file as it is to be on the host.
struct Wanted {
    bool executable = false;
    std::string sum;   // Sha256
    std::size_t size = 0;
    std::string path;  // relative

    // "x 9f86... 1234 src/main.cpp" and a NUL, how a list of them is sent. at: where the entry begins, then where the next one does.
    std::string text() const;
    static bool read(const std::string& list, std::size_t& at, Wanted& out);
};

// Without git's ignore files: what is not the project's source, and what should not leave the computer it is on.
bool leftOutFolder(const std::string& name);
bool leftOutFile(const std::string& name);

// Beginning of the name of a file that is being written in the user's folder, until it takes its place. Never listed.
constexpr const char* kFreshFile = ".codetools-";
// The largest file that is read or written in the user's folder; the IDE's own limit is lower.
constexpr std::size_t kMaxFile = 64u << 20;

// Why codetools doesn't open this folder of the host as a project, for the user; empty: it does. Both absolute, without links in them.
std::string folderRefusal(const std::string& path, const std::string& home);
// A file codetools may change in such a folder: safeRelative(), and not in a ".git" or ".codetools" at any depth.
bool safeInFolder(const std::string& path);

// One file of such a folder in the list of them. The path is the host's: it may be no UTF-8, or no name for Windows.
struct Listed {
    enum class Kind : char { File = 'f', Program = 'x', Link = 'l', Module = 'm', Gone = '-' };   // only the first two are ever copied; Gone: no longer listed, when changes are told

    Kind kind = Kind::File;
    std::size_t size = 0;
    std::string stamp;   // changes when the file does; only to be compared
    std::string path;

    std::string text() const;   // with a NUL at the end, as Wanted's
    static bool read(const std::string& list, std::size_t& at, Listed& out);
};

// What comes before each file's bytes when files are read.
struct Fetched {
    static constexpr std::size_t kMaxText = 1024;

    std::size_t at = 0;   // which of the files asked for
    bool executable = false;
    std::size_t size = 0;
    std::string stamp;
    std::string sum;
    std::string error;    // set: no bytes follow

    static constexpr const char* kGone = "it is gone";   // the error when there is no such file

    std::string text() const;
    static bool read(const std::string& list, std::size_t& at, Fetched& out);
};

} // namespace remote
