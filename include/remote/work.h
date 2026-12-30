// The work folders on a host: ~/.codetools/work/<work>/<area>. "src": a project's files as they were pushed; "run/<program>": a program built here,
// with its data files. Both sides check every name with these.
#pragma once

#include <cstddef>
#include <string>

namespace remote {

constexpr std::size_t kMaxPathBytes = 4096;
constexpr const char* kSourceArea = "src";
constexpr const char* kRunArea = "run/";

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

} // namespace remote
