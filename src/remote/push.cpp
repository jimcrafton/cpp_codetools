#include "remote/push.h"

#include "remote/sha256.h"

#include <git/client.h>
#include <paths/paths.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>

namespace remote {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxFiles = 200000;
constexpr std::size_t kNamedInNote = 5;
constexpr std::size_t kPiece = 256u * 1024u;
constexpr int kPollMs = 100;

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// "3 links are not sent: a, b, c"
void note(std::vector<std::string>& notes, const std::vector<std::string>& names, const std::string& what) {
    if (names.empty()) {
        return;
    }
    std::string text = what + ": ";
    for (std::size_t i = 0; i < names.size() && i < kNamedInNote; ++i) {
        text += (i == 0 ? "" : ", ") + names[i];
    }
    if (names.size() > kNamedInNote) {
        text += " and " + std::to_string(names.size() - kNamedInNote) + " more";
    }
    notes.push_back(text);
}

bool ourFolder(const std::string& path) {
    const std::string first = lower(path.substr(0, path.find('/')));
    return first == ".git" || first == ".codetools";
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

// Without git's ignore files: what is not the project's source, and what should not leave this computer.
bool leftOutFolder(const std::string& name) {
    const std::string n = lower(name);
    return n[0] == '.' || n == "build" || n == "out" || n == "bin" || n == "obj" || n == "node_modules" || n == "__pycache__" || n == "debug" || n == "release" || n == "x64";
}

bool leftOutFile(const std::string& name) {
    return startsOrEnds(lower(name), {".env", "id_rsa", "id_dsa", "id_ecdsa", "id_ed25519", "credentials"},
                        {".pem", ".pfx", ".p12", ".key", ".ppk", ".kdbx", ".obj", ".pdb", ".ilk", ".lib", ".exe", ".dll", ".o", ".a", ".so"});
}

// A folder CMake built in: this computer's cache would break the build on the host. Asked once per folder.
class BuildFolders {
public:
    explicit BuildFolders(fs::path root) : root_(std::move(root)) {}

    // path: a file's, relative to the root, which itself doesn't count.
    bool has(const std::string& path) {
        const std::size_t slash = path.rfind('/');
        if (slash == std::string::npos) {
            return false;
        }
        const std::string folder = path.substr(0, slash);
        const auto found = folders_.find(folder);
        if (found != folders_.end()) {
            return found->second;
        }
        std::error_code ec;
        const bool built = has(folder) || fs::exists(root_ / fs::u8path(folder) / "CMakeCache.txt", ec);
        folders_[folder] = built;
        return built;
    }

private:
    fs::path root_;
    std::map<std::string, bool> folders_;
};

// Files behind a link that leads out of the folder are not the project's. Asked once per folder.
class Inside {
public:
    explicit Inside(const fs::path& root) : root_(paths::CheckedPath::check(root.wstring())) { folders_[root] = true; }

    bool operator()(const fs::path& file) {
        const fs::path folder = file.parent_path();
        const auto found = folders_.find(folder);
        if (found != folders_.end()) {
            return found->second;
        }
        return folders_[folder] = paths::isUnder(paths::CheckedPath::check(folder.wstring()), root_);
    }

private:
    paths::CheckedPath root_;
    std::map<fs::path, bool> folders_;
};

std::vector<std::string> splitNul(const std::string& text) {
    std::vector<std::string> parts;
    for (std::size_t at = 0, end = 0; (end = text.find('\0', at)) != std::string::npos; at = end + 1) {
        parts.push_back(text.substr(at, end - at));
    }
    return parts;
}

// From the host: for the user's eyes only.
std::string shown(const std::string& path) {
    std::string out;
    for (const char c : path.substr(0, 300)) {
        out += static_cast<unsigned char>(c) < ' ' || c == 0x7f ? '?' : c;
    }
    return out;
}

} // namespace

FileList filesOf(const fs::path& folder, git::Client* repository, const std::atomic<bool>& cancel, std::string& error) {
    FileList list;
    const fs::path root = folder.lexically_normal();
    Inside inside(root);
    BuildFolders built(root);
    std::vector<std::string> links;
    std::vector<std::string> modules;
    std::vector<std::string> outside;
    std::map<std::string, std::string> spelled;   // lower-cased, as first seen
    std::vector<std::string> twice;
    const auto add = [&](const std::string& path, bool executable) {
        const fs::path file = root / fs::u8path(path);
        std::error_code ec;
        const fs::file_status status = fs::symlink_status(file, ec);
        if (ec || !fs::exists(status)) {
            return;   // deleted here, not in the index yet
        }
        if (fs::is_symlink(status)) {
            links.push_back(path);
        } else if (fs::is_regular_file(status)) {
            if (!inside(file)) {
                outside.push_back(path);
                return;
            }
            const auto [seen, fresh] = spelled.emplace(lower(path), path);
            if (!fresh) {
                twice.push_back(path + " / " + seen->second);
                return;
            }
            list.files.push_back({path, file, executable});
        }
    };
    if (repository != nullptr) {
        // The folder may be a part of the repository.
        std::error_code ec;
        std::string prefix = fs::relative(root, repository->repository().root, ec).generic_u8string();
        prefix = ec || prefix.empty() || prefix == "." ? std::string() : prefix + "/";
        if (prefix.rfind("../", 0) == 0) {
            error = "the folder is not in its repository";
            return {};
        }
        // "100755 <id> 0\tpath": the mode is git's, as Windows has none. Then the files git doesn't know and doesn't ignore.
        std::vector<std::string> known{"ls-files", "-z", "--stage"};
        std::vector<std::string> others{"ls-files", "-z", "--others", "--exclude-standard"};
        for (std::vector<std::string>* args : {&known, &others}) {
            if (!prefix.empty()) {
                args->insert(args->end(), {"--", ":(top,literal)" + prefix.substr(0, prefix.size() - 1)});
            }
        }
        const git::Output staged = repository->query(known);
        const git::Output untracked = staged.ok() ? repository->query(others) : staged;
        if (!staged.ok() || !untracked.ok()) {
            error = "git can't list the files: " + (staged.ok() ? untracked.err : staged.err);
            return {};
        }
        std::set<std::string> added;
        const auto under = [&](const std::string& path, bool executable) {
            if (path.rfind(prefix, 0) == 0 && !cancel) {
                const std::string own = path.substr(prefix.size());
                if (safeRelative(own) && !ourFolder(own) && added.insert(own).second) {   // a merge conflict lists a file three times
                    add(own, executable);
                }
            }
        };
        for (const std::string& entry : splitNul(staged.out)) {
            const std::size_t tab = entry.find('\t');
            if (tab == std::string::npos) {
                continue;
            }
            const std::string mode = entry.substr(0, 6);
            if (mode == "160000") {
                modules.push_back(entry.substr(tab + 1));
            } else if (mode == "120000") {
                links.push_back(entry.substr(tab + 1));   // on Windows often a file with the target's name in it
            } else {
                under(entry.substr(tab + 1), mode == "100755");
            }
        }
        for (const std::string& path : splitNul(untracked.out)) {
            if (path.rfind(prefix, 0) == 0 && !built.has(path.substr(prefix.size()))) {
                under(path, false);
            }
        }
        // Git is mostly told to ignore it, and cmake needs it there too.
        under(prefix + "CMakeUserPresets.json", false);
    } else {
        std::error_code ec;
        fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
        for (const fs::recursive_directory_iterator end; !ec && it != end && !cancel; it.increment(ec)) {
            std::error_code one;
            const std::string name = it->path().filename().u8string();
            if (it->is_directory(one)) {
                if (it->is_symlink(one) || leftOutFolder(name)) {
                    it.disable_recursion_pending();
                }
            } else if (const std::string path = it->path().lexically_relative(root).generic_u8string(); !leftOutFile(name) && !built.has(path)) {
                add(path, false);
            }
            if (list.files.size() > kMaxFiles) {
                break;
            }
        }
        if (ec) {
            error = "the folder can't be read: " + ec.message();
            return {};
        }
        list.notes.push_back("Without git: build folders, build output and files that look like keys are left out");
    }
    if (list.files.size() > kMaxFiles) {
        error = "there are more than " + std::to_string(kMaxFiles) + " files";
        return {};
    }
    note(list.notes, links, "Links are not sent");
    note(list.notes, modules, "Submodules are not sent");
    note(list.notes, outside, "Not sent, as a link leads them out of the folder");
    note(list.notes, twice, "Not sent, as Windows can't tell the two names apart");
    return list;
}

FileList filesNamed(const fs::path& folder, const std::vector<std::string>& names, const std::atomic<bool>& cancel, std::string& error) {
    FileList list;
    const fs::path root = folder.lexically_normal();
    Inside inside(root);
    std::set<std::string> added;
    std::vector<std::string> links;
    const auto add = [&](const fs::path& file) {
        const std::string path = file.lexically_relative(root).generic_u8string();
        std::error_code ec;
        if (fs::is_symlink(fs::symlink_status(file, ec)) || !inside(file)) {
            links.push_back(path);
        } else if (fs::is_regular_file(file, ec) && added.insert(lower(path)).second) {
            list.files.push_back({path, file, false});
        }
    };
    for (const std::string& name : names) {
        const fs::path place = (root / fs::u8path(name)).lexically_normal();
        std::string path = place.lexically_relative(root).generic_u8string();
        while (!path.empty() && path.back() == '/') {
            path.pop_back();
        }
        if (!safeRelative(path) || ourFolder(path) || !paths::isUnder(place.wstring(), root.wstring())) {
            error = name + " can't be sent along: it is not a file or folder in the project";
            return {};
        }
        const fs::path file = root / fs::u8path(path);
        std::error_code ec;
        const bool there = inside(file);   // before anything looks at it
        if (!there || !fs::exists(file, ec)) {
            error = name + (there ? " can't be sent along: there is no such file" : " can't be sent along: a link leads it out of the project");
            return {};
        }
        if (!fs::is_directory(file, ec) || fs::is_symlink(fs::symlink_status(file, ec))) {
            add(file);
            continue;
        }
        fs::recursive_directory_iterator it(file, fs::directory_options::skip_permission_denied, ec);
        for (const fs::recursive_directory_iterator end; !ec && it != end && !cancel && list.files.size() <= kMaxFiles; it.increment(ec)) {
            std::error_code one;
            if (!it->is_directory(one)) {
                add(it->path());
            }
        }
    }
    if (list.files.size() > kMaxFiles) {
        error = "there are more than " + std::to_string(kMaxFiles) + " files";
        return {};
    }
    note(list.notes, links, "Links are not sent");
    return list;
}

bool SumCache::sum(const fs::path& file, std::string& sum, std::size_t& size, bool& script) {
    std::error_code ec;
    const fs::file_time_type time = fs::last_write_time(file, ec);
    size = ec ? 0 : static_cast<std::size_t>(fs::file_size(file, ec));
    if (ec) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = entries_.find(file);
        if (found != entries_.end() && found->second.time == time && found->second.size == size) {
            sum = found->second.sum;
            script = found->second.script;
            return true;
        }
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return false;
    }
    Sha256 all;
    std::string piece(kPiece, '\0');
    std::size_t total = 0;
    script = false;
    while (in) {
        in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
        const std::size_t got = static_cast<std::size_t>(in.gcount());
        if (total == 0 && got > 2 && piece[0] == '#' && piece[1] == '!') {
            const std::size_t end = piece.find('\n');
            script = end < got && piece[end - 1] == '\r';
        }
        all.add(piece.data(), got);
        total += got;
    }
    if (in.bad()) {
        return false;
    }
    size = total;
    sum = all.finish();
    std::lock_guard<std::mutex> lock(mutex_);
    entries_[file] = {time, size, sum, script};
    return true;
}

namespace {

// What the job says, for the thread that waits.
struct Answers {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<std::string, std::string> lists;   // "send", "conflict", "delete"
    bool planned = false;
    bool ended = false;
    std::string error;

    bool wait(const std::atomic<bool>& cancel, const bool& what) {
        std::unique_lock<std::mutex> lock(mutex);
        while (!what && !ended && !cancel) {
            changed.wait_for(lock, std::chrono::milliseconds(kPollMs));
        }
        return what;
    }
};

std::vector<std::string> named(const std::string& list) {
    std::vector<std::string> names;
    for (const std::string& path : splitNul(list)) {
        if (names.size() < PushResult::kMaxNamed) {
            names.push_back(shown(path));
        }
    }
    return names;
}

} // namespace

PushResult push(Agent& agent, const std::string& work, const std::string& area, const std::vector<LocalFile>& files, SumCache& sums, const std::atomic<bool>& cancel,
                const std::function<void(std::size_t done, std::size_t all)>& progress) {
    PushResult result;
    std::map<std::string, const LocalFile*> local;
    std::map<std::string, std::size_t> sizes;
    std::vector<std::string> scripts;
    std::string list;
    for (const LocalFile& file : files) {
        Wanted wanted;
        bool script = false;
        if (cancel) {
            result.error = "stopped";
            return result;
        }
        if (!sums.sum(file.file, wanted.sum, wanted.size, script)) {
            result.error = file.file.u8string() + " can't be read";
            return result;
        }
        if (script) {
            scripts.push_back(file.path);
        }
        wanted.path = file.path;
        wanted.executable = file.executable;
        list += wanted.text();
        local[file.path] = &file;
        sizes[file.path] = wanted.size;
    }
    note(result.notes, scripts, "Scripts with Windows line ends don't run on Linux (\"*.sh text eol=lf\" in .gitattributes helps)");

    const auto answers = std::make_shared<Answers>();
    const std::uint32_t job = agent.open("push", "{\"work\":" + mcp::jsonQuote(work) + ",\"area\":" + mcp::jsonQuote(area) + "}", [answers](Message& message) {
        std::lock_guard<std::mutex> lock(answers->mutex);
        if (message.type == "data") {
            std::string& kept = answers->lists[message.text("what")];
            if (kept.size() < kMaxFiles * 200) {
                kept += message.data;
            }
        } else if (message.type == "plan") {
            answers->planned = true;
        } else if (message.type == "end") {
            answers->error = message.text("error");
            answers->ended = true;
        }
        answers->changed.notify_all();
        return true;
    });
    if (job == 0) {
        result.error = "not connected";
        return result;
    }
    const auto finish = [&]() {
        if (cancel) {
            agent.cancel(job);
        }
        static const std::atomic<bool> never{false};
        answers->wait(never, answers->ended);
        std::lock_guard<std::mutex> lock(answers->mutex);
        result.error = cancel ? "stopped" : shown(answers->error);
    };
    if (!agent.write(job, list) || !agent.send(job, "listed") || !answers->wait(cancel, answers->planned)) {
        finish();
        return result;
    }
    std::vector<std::string> send;
    {
        std::lock_guard<std::mutex> lock(answers->mutex);
        result.conflicts = named(answers->lists["conflict"]);
        result.removed = named(answers->lists["delete"]);
        send = splitNul(answers->lists["send"]);
    }
    if (!result.conflicts.empty()) {
        finish();
        result.error = "files changed on the host";
        result.removed.clear();
        return result;
    }
    // The host names them: only what we offered, and once.
    std::set<std::string> asked;
    for (const std::string& path : send) {
        if (local.count(path) == 0 || !asked.insert(path).second) {
            agent.cancel(job);
            finish();
            result.error = "the helper program on the host asked for a file it wasn't offered";
            return result;
        }
    }
    std::string piece(kPiece, '\0');
    for (std::size_t i = 0; i < send.size() && !cancel; ++i) {
        std::ifstream in(local[send[i]]->file, std::ios::binary);
        std::size_t left = sizes[send[i]];
        bool gone = false;
        while (left > 0 && !cancel && !gone) {
            const std::size_t want = left < piece.size() ? left : piece.size();
            in.read(piece.data(), static_cast<std::streamsize>(want));
            const std::size_t got = static_cast<std::size_t>(in.gcount());
            if (got == 0) {
                agent.cancel(job);
                finish();
                result.error = send[i] + " changed while it was sent";
                return result;
            }
            gone = !agent.write(job, piece.substr(0, got));
            left -= got;
        }
        if (gone) {
            break;   // its "end" says why
        }
        if (progress) {
            progress(i + 1, send.size());
        }
    }
    finish();
    if (result.error.empty()) {
        result.sent = std::move(send);
    } else {
        result.removed.clear();
    }
    return result;
}

} // namespace remote
