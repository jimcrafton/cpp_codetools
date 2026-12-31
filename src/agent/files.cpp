#include "files.h"

#include <remote/sha256.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <sys/xattr.h>
#endif

namespace agent {

namespace {

constexpr int kFolderFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr int kReadFlags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;   // nonblock: a FIFO may take its place

class File {
public:
    explicit File(int file = -1) : file_(file) {}
    ~File() {
        if (file_ >= 0) {
            const int error = errno;
            ::close(file_);
            errno = error;
        }
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    explicit operator bool() const { return file_ >= 0; }
    operator int() const = delete;
    int get() const { return file_; }
    // A full disk or quota may only show here.
    bool close() { return ::close(std::exchange(file_, -1)) == 0; }

private:
    int file_;
};

long long changedAt(const struct stat& info) {
#ifdef __APPLE__
    return static_cast<long long>(info.st_ctimespec.tv_sec) * 1000000000LL + info.st_ctimespec.tv_nsec;
#else
    return static_cast<long long>(info.st_ctim.tv_sec) * 1000000000LL + info.st_ctim.tv_nsec;
#endif
}

std::string stampOf(const struct stat& info) {
    return std::to_string(modifiedAt(info)) + "-" + std::to_string(changedAt(info)) + "-" + std::to_string(static_cast<unsigned long long>(info.st_ino)) + "-" +
           std::to_string(static_cast<unsigned long long>(info.st_size));
}

std::string freshName() {
    std::random_device random;
    char digits[17];
    std::snprintf(digits, sizeof(digits), "%08x%08x", static_cast<unsigned>(random()), static_cast<unsigned>(random()));
    return std::string(remote::kFreshFile) + digits;
}

bool isFresh(const std::string& path) {
    const std::string start = remote::kFreshFile;
    const std::string name = path.substr(path.rfind('/') + 1);
    return name.size() == start.size() + 16 && name.rfind(start, 0) == 0 && name.find_first_not_of("0123456789abcdef", start.size()) == std::string::npos;
}

bool notThere(int error) {
    return error == ENOENT;
}

// A link, or a file where a folder should be.
bool somethingElse(int error) {
    return error == ELOOP || error == ENOTDIR || error == EMLINK;
}

Change failed(const std::string& what) {
    Change change;
    change.error = why(what);
    return change;
}

Change conflict(bool other) {
    Change change;
    change.is = Change::Is::Conflict;
    change.other = other;
    return change;
}

// What has a name in a folder.
struct Found {
    enum class Is { Missing, File, Other, Failed };   // Failed: errno

    Is is = Is::Failed;
    struct stat info {};
    std::string sum;
};

Found look(int folder, const std::string& name) {
    Found found;
    if (::fstatat(folder, name.c_str(), &found.info, AT_SYMLINK_NOFOLLOW) != 0) {
        found.is = notThere(errno) ? Found::Is::Missing : Found::Is::Failed;
        return found;
    }
    if (!S_ISREG(found.info.st_mode)) {
        found.is = Found::Is::Other;
        return found;
    }
    const File file(::openat(folder, name.c_str(), kReadFlags));
    if (!file) {
        found.is = notThere(errno) ? Found::Is::Missing : somethingElse(errno) ? Found::Is::Other : Found::Is::Failed;
        return found;
    }
    if (::fstat(file.get(), &found.info) != 0) {
        return found;
    }
    if (!S_ISREG(found.info.st_mode)) {
        found.is = Found::Is::Other;
        return found;
    }
    found.sum = sumOf(file.get());
    found.is = found.sum.empty() ? Found::Is::Failed : Found::Is::File;
    return found;
}

Found lookFor(const Folder& root, const std::string& path, int& folder, std::string& name) {
    folder = root.parentOf(path, name, false);
    if (folder >= 0) {
        return look(folder, name);
    }
    Found found;
    found.is = notThere(errno) ? Found::Is::Missing : somethingElse(errno) ? Found::Is::Other : Found::Is::Failed;
    return found;
}

// Conflict or Done, with what is there.
Change as(Change::Is is, const Found& found) {
    Change change;
    change.is = is;
    change.other = found.is == Found::Is::Other;
    if (found.is == Found::Is::File) {
        change.sum = found.sum;
        change.stamp = stampOf(found.info);
    }
    return change;
}

// Still the file that look() read?
bool unchanged(int folder, const std::string& name, const Found& found) {
    struct stat now {};
    return ::fstatat(folder, name.c_str(), &now, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(now.st_mode) && now.st_dev == found.info.st_dev && stampOf(now) == stampOf(found.info);
}

// Moves a file to a name that nothing has. EEXIST: something has.
bool moveToNew(int from, const std::string& name, int to, const std::string& newName) {
#ifdef __linux__
    constexpr unsigned kNoReplace = 1;   // RENAME_NOREPLACE
    if (::syscall(SYS_renameat2, from, name.c_str(), to, newName.c_str(), kNoReplace) == 0) {
        return true;
    }
#else
    if (::renameatx_np(from, name.c_str(), to, newName.c_str(), RENAME_EXCL) == 0) {
        return true;
    }
#endif
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP) {
        return false;
    }
    // A file system without it.
    struct stat info {};
    if (::fstatat(to, newName.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        errno = EEXIST;
        return false;
    }
    return notThere(errno) && ::renameat(from, name.c_str(), to, newName.c_str()) == 0;
}

// Has more to it than its content and mode, which a new file in its place would lose.
bool hasExtras(int file) {
#ifdef __linux__
    std::string names(4096, '\0');
    const ssize_t size = ::flistxattr(file, names.data(), names.size());
    if (size < 0) {
        return errno == ERANGE;
    }
    names.resize(static_cast<std::size_t>(size));
    for (std::size_t at = 0; at < names.size(); at = names.find('\0', at) + 1) {
        if (names.compare(at, 9, "security.") != 0) {   // SELinux: each file has one, and the new one gets its own
            return true;
        }
    }
#else
    (void)file;
#endif
    return false;
}

bool writeAt(int file, const char* data, std::size_t size, std::size_t at) {
    while (size > 0) {
        const ssize_t wrote = ::pwrite(file, data, size, static_cast<off_t>(at));
        if (wrote > 0) {
            data += wrote;
            size -= static_cast<std::size_t>(wrote);
            at += static_cast<std::size_t>(wrote);
        } else if (wrote == 0 || errno != EINTR) {
            return false;
        }
    }
    return true;
}

bool readAll(int file, std::size_t size, std::string& bytes) {
    bytes.resize(size);
    std::size_t have = 0;
    while (have < size) {
        const ssize_t got = ::read(file, &bytes[have], size - have);
        if (got > 0) {
            have += static_cast<std::size_t>(got);
        } else if (got == 0) {
            break;
        } else if (errno != EINTR) {
            return false;
        }
    }
    bytes.resize(have);
    return true;
}

// The same file with new content. What it grows by comes first: a full disk shows before anything of the old is gone. Else the old is put back.
Change writeInPlace(int folder, const std::string& name, const Found& found, const std::string& path, const std::string& bytes, const std::string& sum) {
    const File file(::openat(folder, name.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC));
    if (!file) {
        return failed(path + " can't be written");
    }
    std::string old;
    struct stat info {};
    const std::size_t size = static_cast<std::size_t>(found.info.st_size);
    if (size > remote::kMaxFile) {
        errno = EFBIG;
        return failed(path + " can't be written");
    }
    if (!readAll(file.get(), size, old) || ::fstat(file.get(), &info) != 0) {
        return failed(path + " can't be read");
    }
    if (!S_ISREG(info.st_mode) || info.st_dev != found.info.st_dev || stampOf(info) != stampOf(found.info) || remote::Sha256::of(old) != found.sum) {
        return as(Change::Is::Conflict, look(folder, name));
    }
    const std::size_t head = bytes.size() < size ? bytes.size() : size;
    if (!writeAt(file.get(), bytes.data() + head, bytes.size() - head, head) || !writeAt(file.get(), bytes.data(), head, 0) ||
        ::ftruncate(file.get(), static_cast<off_t>(bytes.size())) != 0) {
        Change change = failed(path + " can't be written");
        if (!writeAt(file.get(), old.data(), old.size(), 0) || ::ftruncate(file.get(), static_cast<off_t>(old.size())) != 0) {
            change.error += ", and it could not be put back as it was";
        }
        return change;
    }
    Change change;
    if (::fstat(file.get(), &info) != 0) {
        return failed(path + " can't be read");
    }
    change.is = Change::Is::Done;
    change.sum = sum;
    change.stamp = stampOf(info);
    return change;
}

// Runs git in the folder. False: it didn't work, and `problem` is its first line.
bool runGit(const std::string& folder, build::Environment env, const std::vector<std::string>& args, const std::atomic<bool>& killed, std::string& out, std::string& problem,
            const std::string* input = nullptr, int alsoGood = 0) {
    constexpr std::size_t kMaxOutput = 128u << 20;
    for (const char* name : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_PREFIX", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT"}) {
        env.erase(name);
    }
    env["GIT_OPTIONAL_LOCKS"] = "0";
    env["GIT_NO_LAZY_FETCH"] = "1";
    build::ProcessOptions options;
    options.args = {"git", "--no-pager", "-c", "core.fsmonitor=false"};   // that one names a program
    options.args.insert(options.args.end(), args.begin(), args.end());
    options.env = std::move(env);
    options.cwd = folder;
    options.lowPriority = false;
    options.input = input != nullptr;
    bool tooMuch = false;
    options.rawOutput = [&](const char* data, std::size_t size) {
        tooMuch = tooMuch || out.size() + size > kMaxOutput;
        if (!tooMuch) {
            out.append(data, size);
        }
    };
    std::mutex mutex;
    std::condition_variable changed;
    std::string said;
    options.errorLines = [&said](const std::string& line) {
        if (said.empty()) {
            said = line;
        }
    };
    bool done = false;
    int code = -1;
    build::Process process;
    if (!process.start(options, {}, [&](int exitCode) {
            std::lock_guard<std::mutex> lock(mutex);
            code = exitCode;
            done = true;
            changed.notify_all();
        }, problem)) {
        return false;
    }
    if (input != nullptr) {
        process.write(*input);
        process.closeInput();
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        while (!done && !killed) {
            changed.wait_for(lock, std::chrono::milliseconds(50));
        }
    }
    process.kill();
    process.wait();
    problem = tooMuch ? "git listed too much" : said.empty() ? "git failed" : said;
    return (code == 0 || code == alsoGood) && !tooMuch;
}

// Looks up listed files; those of one folder come together, so it stays open.
class Lister {
public:
    Lister(const Folder& root, const std::function<void(const remote::Listed&)>& add) : root_(root), add_(add) {}
    ~Lister() { close(); }
    Lister(const Lister&) = delete;
    Lister& operator=(const Lister&) = delete;

    std::size_t count() const { return seen_.size(); }

    // One that isn't there, or that nobody can copy (a socket), is left out.
    void add(const std::string& path, bool module = false) {
        if (!remote::safeInFolder(path) || isFresh(path) || !seen_.insert(path).second) {
            return;
        }
        struct stat info {};
        std::string name;
        if (!enter(path, name) || ::fstatat(folder_, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
            return;
        }
        remote::Listed file;
        if (module || S_ISDIR(info.st_mode)) {
            file.kind = remote::Listed::Kind::Module;
        } else if (S_ISLNK(info.st_mode)) {
            file.kind = remote::Listed::Kind::Link;
        } else if (S_ISREG(info.st_mode)) {
            file.kind = (info.st_mode & S_IXUSR) != 0 ? remote::Listed::Kind::Program : remote::Listed::Kind::File;
            file.size = static_cast<std::size_t>(info.st_size);
        } else {
            return;
        }
        file.stamp = stampOf(info);
        file.path = path;
        add_(file);
    }

    // In a folder CMake built in, below the root?
    bool built(const std::string& path) {
        const std::size_t slash = path.rfind('/');
        if (slash == std::string::npos) {
            return false;
        }
        const std::string folder = path.substr(0, slash);
        const auto known = built_.find(folder);
        if (known != built_.end()) {
            return known->second;
        }
        struct stat info {};
        std::string name;
        const bool is = built(folder) || (enter(folder + "/CMakeCache.txt", name) && ::fstatat(folder_, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0);
        built_[folder] = is;
        return is;
    }

private:
    void close() {
        if (folder_ >= 0) {
            ::close(folder_);
        }
        folder_ = -1;
    }
    bool enter(const std::string& path, std::string& name) {
        const std::size_t slash = path.rfind('/');
        const std::string folder = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
        if (folder_ < 0 || folder != at_) {
            close();
            folder_ = root_.parentOf(path, name, false);
            at_ = folder;
        }
        name = path.substr(folder.size());
        return folder_ >= 0;
    }

    const Folder& root_;
    const std::function<void(const remote::Listed&)>& add_;
    std::set<std::string> seen_;
    std::map<std::string, bool> built_;
    std::string at_;
    int folder_ = -1;
};

// Everything below `folder` (which it closes) but build folders, build output and what looks like keys.
bool walk(int folder, const std::string& prefix, std::size_t depth, const std::atomic<bool>& killed, Lister& lister) {
    constexpr std::size_t kMaxDepth = 100;
    DIR* all = ::fdopendir(folder);
    if (all == nullptr) {
        ::close(folder);
        return false;
    }
    std::vector<std::string> names;
    while (const dirent* entry = ::readdir(all)) {
        const std::string name = entry->d_name;
        if (name != "." && name != "..") {
            names.push_back(name);
        }
    }
    std::sort(names.begin(), names.end());
    const bool skip = !prefix.empty() && std::binary_search(names.begin(), names.end(), "CMakeCache.txt");
    for (const std::string& name : names) {
        if (skip || killed || lister.count() > ProjectFolder::kMaxFiles) {
            break;
        }
        struct stat info {};
        if (::fstatat(::dirfd(all), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
            continue;
        }
        if (!S_ISDIR(info.st_mode)) {
            if (!remote::leftOutFile(name)) {
                lister.add(prefix + name);
            }
        } else if (!remote::leftOutFolder(name) && depth < kMaxDepth) {
            const int next = ::openat(::dirfd(all), name.c_str(), kFolderFlags);
            if (next >= 0) {
                walk(next, prefix + name + "/", depth + 1, killed, lister);
            }
        }
    }
    ::closedir(all);
    return true;
}

} // namespace

long long modifiedAt(const struct stat& info) {
#ifdef __APPLE__
    return static_cast<long long>(info.st_mtimespec.tv_sec) * 1000000000LL + info.st_mtimespec.tv_nsec;
#else
    return static_cast<long long>(info.st_mtim.tv_sec) * 1000000000LL + info.st_mtim.tv_nsec;
#endif
}

bool writeAll(int file, const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t wrote = ::write(file, data, size);
        if (wrote > 0) {
            data += wrote;
            size -= static_cast<std::size_t>(wrote);
        } else if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

std::string sumOf(int file) {
    remote::Sha256 sum;
    std::string buffer(256u * 1024u, '\0');
    for (;;) {
        const ssize_t got = ::read(file, buffer.data(), buffer.size());
        if (got > 0) {
            sum.add(buffer.data(), static_cast<std::size_t>(got));
        } else if (got == 0) {
            return sum.finish();
        } else if (errno != EINTR) {
            return {};
        }
    }
}

std::string why(const std::string& what) {
    return what + ": " + std::strerror(errno);
}

Folder::~Folder() {
    if (folder_ >= 0) {
        ::close(folder_);
    }
}

bool Folder::open(const std::string& base, const std::string& relative) {
    folder_ = ::open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (folder_ < 0) {
        return false;
    }
    std::string name;
    const int last = parentOf(relative + "/x", name, true);
    ::close(folder_);
    folder_ = last;
    return folder_ >= 0;
}

bool Folder::openExisting(const std::string& path) {
    if (path.size() < 2 || path[0] != '/') {
        errno = EINVAL;
        return false;
    }
    folder_ = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (folder_ < 0) {
        return false;
    }
    std::string name;
    const int last = parentOf(path.substr(1) + "/x", name, false);
    const int error = errno;
    ::close(folder_);
    errno = error;
    folder_ = last;
    return folder_ >= 0;
}

int Folder::parentOf(const std::string& path, std::string& name, bool make) const {
    if (!remote::safeRelative(path)) {
        errno = EINVAL;
        return -1;
    }
    int folder = ::fcntl(folder_, F_DUPFD_CLOEXEC, 3);
    std::size_t at = 0;
    for (std::size_t end = path.find('/'); folder >= 0 && end != std::string::npos; end = path.find('/', at)) {
        const std::string part = path.substr(at, end - at);
        at = end + 1;
        int next = ::openat(folder, part.c_str(), kFolderFlags);
        if (next < 0 && errno == ENOENT && make && (::mkdirat(folder, part.c_str(), 0777) == 0 || errno == EEXIST)) {
            next = ::openat(folder, part.c_str(), kFolderFlags);
        }
        const int error = errno;
        ::close(folder);
        errno = error;
        folder = next;
    }
    name = path.substr(at);
    return folder;
}

bool Folder::remove(const std::string& path) const {
    std::string name;
    const int folder = parentOf(path, name, false);
    if (folder < 0) {
        return errno == ENOENT;
    }
    const bool removed = ::unlinkat(folder, name.c_str(), 0) == 0 || errno == ENOENT;
    ::close(folder);
    for (std::size_t end = path.rfind('/'); removed && end != std::string::npos; end = path.rfind('/', end - 1)) {
        const int above = parentOf(path.substr(0, end), name, false);
        const bool empty = above >= 0 && ::unlinkat(above, name.c_str(), AT_REMOVEDIR) == 0;   // fails when something is in it
        if (above >= 0) {
            ::close(above);
        }
        if (!empty || end == 0) {
            break;
        }
    }
    return removed;
}

namespace {

// The folders on the way to a file, made when missing; gone again unless kept.
class Way {
public:
    Way(const Folder& root, const std::string& path) : root_(root) {
        for (std::size_t end = path.find('/'); end != std::string::npos; end = path.find('/', end + 1)) {
            std::string name;
            const std::string part = path.substr(0, end);
            const File above(root.parentOf(part, name, false));
            struct stat info {};
            if (!above || ::fstatat(above.get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
                made_.push_back(part);
            }
        }
        folder_ = root.parentOf(path, name_, true);
        error_ = errno;
    }
    ~Way() {
        if (folder_ >= 0) {
            ::close(folder_);
        }
        for (auto it = made_.rbegin(); it != made_.rend() && !kept_; ++it) {
            std::string name;
            const File above(root_.parentOf(*it, name, false));
            if (above) {
                ::unlinkat(above.get(), name.c_str(), AT_REMOVEDIR);
            }
        }
    }
    Way(const Way&) = delete;
    Way& operator=(const Way&) = delete;

    int folder() const { return folder_; }
    int error() const { return error_; }
    const std::string& name() const { return name_; }
    void keep() { kept_ = true; }

private:
    const Folder& root_;
    std::vector<std::string> made_;
    std::string name_;
    int folder_ = -1;
    int error_ = 0;
    bool kept_ = false;
};

Change badPath() {
    Change change;
    change.error = "it is no file of the project";
    return change;
}

} // namespace

ProjectFolder::ListResult ProjectFolder::list(const build::Environment& env, const std::atomic<bool>& killed, const std::function<void(const remote::Listed&)>& add) const {
    ListResult result;
    Folder root;
    if (!root.openExisting(path_)) {
        result.error = why(path_ + " can't be opened");
        return result;
    }
    Lister lister(root, add);
    std::string known;
    std::string others;
    // "100755 <id> 0\tpath". git lists only what is below its folder, relative to it.
    result.git = runGit(path_, env, {"ls-files", "-z", "--stage"}, killed, known, result.note) &&
                 runGit(path_, env, {"ls-files", "-z", "--others", "--exclude-standard"}, killed, others, result.note);
    if (killed) {
        result.error = "stopped";
        return result;
    }
    if (result.git) {
        result.note.clear();
        for (std::size_t at = 0, end = 0; (end = known.find('\0', at)) != std::string::npos && lister.count() <= kMaxFiles && !killed; at = end + 1) {
            const std::size_t tab = known.find('\t', at);
            if (tab < end) {
                lister.add(known.substr(tab + 1, end - tab - 1), known.compare(at, 6, "160000") == 0);
            }
        }
        for (std::size_t at = 0, end = 0; (end = others.find('\0', at)) != std::string::npos && lister.count() <= kMaxFiles && !killed; at = end + 1) {
            std::string path = others.substr(at, end - at);
            const bool module = !path.empty() && path.back() == '/';   // another repository in this one
            if (module) {
                path.pop_back();
            }
            if (!lister.built(path)) {
                lister.add(path, module);
            }
        }
        lister.add("CMakeUserPresets.json");   // git is mostly told to ignore it
    } else if (!walk(::fcntl(root.descriptor(), F_DUPFD_CLOEXEC, 3), {}, 0, killed, lister)) {
        result.error = why(path_ + " can't be read");
    }
    if (killed) {
        result.error = "stopped";
    } else if (lister.count() > kMaxFiles) {
        result.error = "there are more than " + std::to_string(kMaxFiles) + " files";
    }
    return result;
}

void ProjectFolder::read(const std::string& path, std::size_t maxSize, remote::Fetched& header, std::string& bytes) const {
    constexpr int kTries = 3;
    Folder root;
    std::string name;
    bytes.clear();
    if (!remote::safeInFolder(path)) {
        header.error = "it is no file of the project";
        return;
    }
    if (!root.openExisting(path_)) {
        header.error = why("the folder can't be opened");
        return;
    }
    const File folder(root.parentOf(path, name, false));
    for (int i = 0; folder && i < kTries; ++i) {
        const File file(::openat(folder.get(), name.c_str(), kReadFlags));
        struct stat before {};
        struct stat after {};
        if (!file || ::fstat(file.get(), &before) != 0) {
            break;
        }
        if (!S_ISREG(before.st_mode)) {
            header.error = "it is no file";
            return;
        }
        if (static_cast<std::size_t>(before.st_size) > maxSize) {
            header.error = "it is too large";
            return;
        }
        if (!readAll(file.get(), static_cast<std::size_t>(before.st_size), bytes) || ::fstat(file.get(), &after) != 0) {
            break;
        }
        if (stampOf(before) == stampOf(after) && bytes.size() == static_cast<std::size_t>(before.st_size)) {
            header.executable = (after.st_mode & S_IXUSR) != 0;
            header.size = bytes.size();
            header.stamp = stampOf(after);
            header.sum = remote::Sha256::of(bytes);
            return;
        }
        errno = EBUSY;
    }
    bytes.clear();
    header.error = errno == EBUSY ? "it changes all the time" : errno == ENOENT || errno == ENOTDIR ? remote::Fetched::kGone : std::strerror(errno);
}

bool ProjectFolder::ignored(const build::Environment& env, const std::atomic<bool>& killed, const std::string& paths, std::string& found) const {
    constexpr int kNoneIsIgnored = 1;
    std::string problem;
    Folder root;
    return root.openExisting(path_) && runGit(path_, env, {"check-ignore", "-z", "--stdin"}, killed, found, problem, &paths, kNoneIsIgnored);
}

Change ProjectFolder::write(const std::string& path, const std::string& old, const std::string& bytes, bool executable) const {
    if (!remote::safeInFolder(path)) {
        return badPath();
    }
    Folder root;
    if (!root.openExisting(path_)) {
        return failed(path_ + " can't be opened");
    }
    const std::string sum = remote::Sha256::of(bytes);
    int there = -1;
    std::string name;
    const Found found = lookFor(root, path, there, name);
    const File folder(there);
    if (found.is == Found::Is::Failed) {
        return failed(path + " can't be read");
    }
    if (found.is == Found::Is::File && found.sum == sum) {
        return as(Change::Is::Done, found);
    }
    if (found.is == Found::Is::Other || found.sum != old) {
        return as(Change::Is::Conflict, found);
    }

    const bool fresh = found.is == Found::Is::Missing;
    if (!fresh && ::faccessat(folder.get(), name.c_str(), W_OK, 0) != 0) {
        return failed(path + " can't be written");
    }
    if (!fresh) {
        const File now(::openat(folder.get(), name.c_str(), kReadFlags));
        if (!now) {
            return failed(path + " can't be read");
        }
        if (found.info.st_nlink > 1 || found.info.st_uid != ::geteuid() || hasExtras(now.get())) {
            return writeInPlace(folder.get(), name, found, path, bytes, sum);
        }
    }
    Way way(root, path);
    if (way.folder() < 0) {
        errno = way.error();
        return somethingElse(errno) ? conflict(true) : failed(path + " can't be written");
    }
    const std::string temporary = freshName();
    File out(::openat(way.folder(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, fresh && executable ? 0777 : 0666));
    if (!out) {
        // The user may write the file, but nothing new beside it.
        return !fresh && (errno == EACCES || errno == EPERM) ? writeInPlace(folder.get(), name, found, path, bytes, sum) : failed(path + " can't be written");
    }
    struct stat info {};
    bool ok = writeAll(out.get(), bytes.data(), bytes.size()) && ::fstat(out.get(), &info) == 0;
    if (ok && !fresh) {
        if (info.st_gid != found.info.st_gid && ::fchown(out.get(), static_cast<uid_t>(-1), found.info.st_gid) != 0) {
            ::unlinkat(way.folder(), temporary.c_str(), 0);
            return writeInPlace(folder.get(), name, found, path, bytes, sum);
        }
        ok = ::fchmod(out.get(), found.info.st_mode & 0777) == 0;
    }
    ok = out.close() && ok;
    Change change;
    if (!ok) {
        change = failed(path + " can't be written");
    } else if (!fresh && !unchanged(way.folder(), name, found)) {
        change = as(Change::Is::Conflict, look(way.folder(), name));
    } else if (fresh ? !moveToNew(way.folder(), temporary, way.folder(), way.name()) : ::renameat(way.folder(), temporary.c_str(), way.folder(), name.c_str()) != 0) {
        change = errno == EEXIST ? as(Change::Is::Conflict, look(way.folder(), way.name())) : failed(path + " can't be written");
    } else {
        way.keep();
        // Not from before the rename: that changes the stamp.
        if (::fstatat(way.folder(), way.name().c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
            change.stamp = stampOf(info);
        }
        change.is = Change::Is::Done;
        change.sum = sum;
        return change;
    }
    ::unlinkat(way.folder(), temporary.c_str(), 0);
    return change;
}

Change ProjectFolder::remove(const std::string& path, const std::string& old) const {
    if (!remote::safeInFolder(path)) {
        return badPath();
    }
    Folder root;
    if (!root.openExisting(path_)) {
        return failed(path_ + " can't be opened");
    }
    int there = -1;
    std::string name;
    const Found found = lookFor(root, path, there, name);
    const File folder(there);
    if (found.is == Found::Is::Failed) {
        return failed(path + " can't be read");
    }
    if (found.is == Found::Is::Missing) {
        return as(Change::Is::Done, found);
    }
    if (found.is == Found::Is::Other || found.sum != old || !unchanged(folder.get(), name, found)) {
        return as(Change::Is::Conflict, found);
    }
    if (::unlinkat(folder.get(), name.c_str(), 0) != 0 && !notThere(errno)) {
        return failed(path + " can't be deleted");
    }
    Change change;
    change.is = Change::Is::Done;
    return change;
}

Change ProjectFolder::rename(const std::string& from, const std::string& to, const std::string& old) const {
    if (!remote::safeInFolder(from) || !remote::safeInFolder(to) || from == to) {
        return badPath();
    }
    Folder root;
    if (!root.openExisting(path_)) {
        return failed(path_ + " can't be opened");
    }
    int there = -1;
    std::string name;
    const Found found = lookFor(root, from, there, name);
    const File folder(there);
    int thereNew = -1;
    std::string newName;
    const Found target = lookFor(root, to, thereNew, newName);
    const File newFolder(thereNew);
    if (found.is == Found::Is::Failed || target.is == Found::Is::Failed) {
        return failed((found.is == Found::Is::Failed ? from : to) + " can't be read");
    }
    if (found.is == Found::Is::Missing && target.is == Found::Is::File && target.sum == old) {
        return as(Change::Is::Done, target);   // the answer to the first time got lost
    }
    if (target.is != Found::Is::Missing) {
        return as(Change::Is::Conflict, target);
    }
    if (found.is != Found::Is::File || found.sum != old || !unchanged(folder.get(), name, found)) {
        return as(Change::Is::Conflict, found);
    }
    Way way(root, to);
    if (way.folder() < 0) {
        errno = way.error();
        return somethingElse(errno) ? conflict(true) : failed(to + " can't be made");
    }
    if (!moveToNew(folder.get(), name, way.folder(), way.name())) {
        return errno == EEXIST ? as(Change::Is::Conflict, look(way.folder(), way.name())) : failed(from + " can't be renamed");
    }
    way.keep();
    Change change;
    struct stat info {};
    if (::fstatat(way.folder(), way.name().c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
        change.stamp = stampOf(info);
    }
    change.is = Change::Is::Done;
    change.sum = old;
    return change;
}

Change ProjectFolder::removeFolder(const std::string& path) const {
    if (!remote::safeInFolder(path)) {
        return badPath();
    }
    Folder root;
    if (!root.openExisting(path_)) {
        return failed(path_ + " can't be opened");
    }
    std::string name;
    const File folder(root.parentOf(path, name, false));
    Change change;
    if ((folder && ::unlinkat(folder.get(), name.c_str(), AT_REMOVEDIR) == 0) || notThere(errno)) {
        change.is = Change::Is::Done;
        return change;
    }
    return somethingElse(errno) || errno == ENOTEMPTY || errno == EEXIST ? conflict(true) : failed(path + " can't be deleted");
}

} // namespace agent
