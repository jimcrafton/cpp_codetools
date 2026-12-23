#include "build/directories.h"

#include "text.h"

#include <mutex>

namespace build {

namespace {

std::mutex& directoriesMutex() {
    static std::mutex m;
    return m;
}

Directories& current() {
    static Directories value;
    return value;
}

std::vector<std::string> split(const std::string& list) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= list.size()) {
        std::size_t end = list.find(';', start);
        if (end == std::string::npos) {
            end = list.size();
        }
        if (std::string item = text::trim(list.substr(start, end - start)); !item.empty()) {
            out.push_back(std::move(item));
        }
        start = end + 1;
    }
    return out;
}

// False, with the reason in `problems`, when `item` is no folder.
bool readFolder(std::string item, const std::string& list, std::filesystem::path& out, std::vector<std::string>& problems) {
    if (item.size() >= 2 && item.front() == '"' && item.back() == '"') {
        item = item.substr(1, item.size() - 2);
    }
    const std::filesystem::path folder = std::filesystem::u8path(item).lexically_normal().make_preferred();
    std::error_code ec;
    if (!folder.is_absolute()) {
        problems.push_back(list + ": " + item + " is not a full path; it is left out");
        return false;
    }
    if (!std::filesystem::is_directory(folder, ec)) {
        problems.push_back(list + ": there is no folder " + item + "; it is left out");
        return false;
    }
    out = folder;
    return true;
}

std::vector<std::filesystem::path> readFolders(const std::string& text, const std::string& list, std::vector<std::string>& problems) {
    std::vector<std::filesystem::path> out;
    for (const std::string& item : split(text)) {
        std::filesystem::path folder;
        if (readFolder(item, list, folder, problems)) {
            out.push_back(std::move(folder));
        }
    }
    return out;
}

std::string joined(const std::vector<std::filesystem::path>& folders) {
    std::string out;
    for (const std::filesystem::path& folder : folders) {
        out += (out.empty() ? "" : ";") + folder.u8string();
    }
    return out;
}

void add(Environment& env, const char* name, const std::string& folders, bool first) {
    if (folders.empty()) {
        return;
    }
    std::string& value = env[name];
    while (!value.empty() && value.back() == ';') {
        value.pop_back();
    }
    value = value.empty() ? folders : first ? folders + ";" + value : value + ";" + folders;
}

} // namespace

Environment Directories::apply(const Environment& base) const {
    Environment env = base;
    add(env, "PATH", joined(tools), true);
    add(env, "INCLUDE", joined(includes), false);
    add(env, "LIB", joined(libraries), false);
    return env;
}

bool Directories::operator==(const Directories& o) const {
    return tools == o.tools && includes == o.includes && libraries == o.libraries && named == o.named;
}

Directories readDirectories(const DirectoryLists& lists, std::vector<std::string>& problems) {
    Directories out;
    out.tools = readFolders(lists.tools, "Tool folders", problems);
    out.includes = readFolders(lists.includes, "Include folders", problems);
    out.libraries = readFolders(lists.libraries, "Library folders", problems);
    for (const std::string& item : split(lists.named)) {
        const std::size_t equals = item.find('=');
        const std::string name = equals == std::string::npos ? std::string() : text::trim(item.substr(0, equals));
        std::filesystem::path folder;
        if (name.empty()) {
            problems.push_back("Named folders: " + item + " is not name=folder; it is left out");
        } else if (readFolder(text::trim(item.substr(equals + 1)), "Named folders", folder, problems)) {
            out.named[name] = folder;
        }
    }
    return out;
}

void setDirectories(const Directories& directories) {
    std::lock_guard<std::mutex> lock(directoriesMutex());
    current() = directories;
}

Directories directories() {
    std::lock_guard<std::mutex> lock(directoriesMutex());
    return current();
}

} // namespace build
