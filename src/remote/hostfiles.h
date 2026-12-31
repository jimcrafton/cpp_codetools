// The host's file names and text on this computer. Internal to `remote`.
#pragma once

#include <filesystem>
#include <fstream>
#include <regex>
#include <string>
#include <vector>

namespace remote {

inline bool nameChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || static_cast<unsigned char>(c) >= 0x80;
}

// Every `from` that is a whole path or the start of one, as `to`.
inline std::string replaceFolder(const std::string& text, const std::string& from, const std::string& to) {
    std::string out;
    std::size_t at = 0;
    for (std::size_t found = text.find(from); found != std::string::npos; found = text.find(from, at)) {
        const std::size_t end = found + from.size();
        const bool whole = (found == 0 || !nameChar(text[found - 1])) && (end == text.size() || !nameChar(text[end]));
        out.append(text, at, found - at);
        out += whole ? to : from;
        at = end;
    }
    return out.append(text, at, std::string::npos);
}

// Can be a file's name on Windows.
inline bool windowsName(const std::string& part) {
    if (part.empty() || part.find_first_of("\\:*?\"<>|") != std::string::npos || part.back() == '.' || part.back() == ' ') {
        return false;
    }
    for (const char c : part) {
        if (static_cast<unsigned char>(c) < ' ') {
            return false;
        }
    }
    static const std::regex device("(con|prn|aux|nul|com[0-9]|lpt[0-9])([.].*)?", std::regex::icase);
    return !std::regex_match(part, device);
}

// A line for the user: "Links are not sent: a, b and 3 more". None when there are no names.
inline void note(std::vector<std::string>& notes, const std::vector<std::string>& names, const std::string& what) {
    constexpr std::size_t kNamed = 5;
    if (names.empty()) {
        return;
    }
    std::string text = what + ": ";
    for (std::size_t i = 0; i < names.size() && i < kNamed; ++i) {
        text += (i == 0 ? "" : ", ") + names[i];
    }
    if (names.size() > kNamed) {
        text += " and " + std::to_string(names.size() - kNamed) + " more";
    }
    notes.push_back(text);
}

inline bool writeFile(const std::filesystem::path& file, const std::string& bytes) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return static_cast<bool>(out);
}

inline std::string readFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// A copy of a host's file: read-only, since an edit would go nowhere. Untouched when it is the same already.
inline bool writeCopy(const std::filesystem::path& file, const std::string& bytes, bool& written) {
    namespace fs = std::filesystem;
    std::error_code ec;
    written = false;
    const std::uintmax_t size = fs::file_size(file, ec);
    if (!ec && size == bytes.size() && readFile(file) == bytes) {
        return true;
    }
    constexpr fs::perms kWrite = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
    if (!ec) {
        fs::permissions(file, kWrite, fs::perm_options::add, ec);
    }
    written = writeFile(file, bytes);
    fs::permissions(file, kWrite, fs::perm_options::remove, ec);
    return written;
}

} // namespace remote
