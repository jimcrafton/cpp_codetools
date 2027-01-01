#include "watch.h"

#include "folder.h"

#include <mcp/json.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/inotify.h>
#include <sys/vfs.h>
#endif

namespace agent {

namespace {

constexpr std::size_t kPiece = 256u * 1024u;

std::string parentOf(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

#ifdef __linux__
// The system tells only of what is done through this computer.
bool isShared(const std::string& path) {
    struct statfs info {};
    if (::statfs(path.c_str(), &info) != 0) {
        return false;
    }
    switch (static_cast<unsigned long>(info.f_type) & 0xffffffffUL) {
    case 0x6969:        // NFS
    case 0x517b:        // SMB
    case 0xff534d42:    // CIFS
    case 0xfe534d42:    // SMB 2
    case 0x01021997:    // 9p: Windows' drives in WSL
    case 0x65735546:    // FUSE: sshfs and others
    case 0x00c36400:    // Ceph
    case 0x5346414f:    // AFS
        return true;
    default:
        return false;
    }
}
#endif

} // namespace

FolderWatcher::FolderWatcher(std::string path, build::Environment env, bool polling)
    : path_(std::move(path)), env_(std::move(env)), folder_(path_), polling_(polling ? "it was asked for" : "") {
    if (::pipe(wake_) == 0) {
        for (const int end : wake_) {
            ::fcntl(end, F_SETFD, FD_CLOEXEC);
        }
    }
}

FolderWatcher::~FolderWatcher() {
    for (const int file : {wake_[0], wake_[1], events_}) {
        if (file >= 0) {
            ::close(file);
        }
    }
}

void FolderWatcher::stop() {
    if (!stopped_.exchange(true) && wake_[1] >= 0) {
        const char byte = 0;
        [[maybe_unused]] const ssize_t wrote = ::write(wake_[1], &byte, 1);   // never read: every wait ends from now on
    }
}

void FolderWatcher::poll(const std::string& why) {
    polling_ = why;
    if (events_ >= 0) {
        ::close(events_);
    }
    events_ = -1;
    watches_.clear();
    watched_.clear();
}

bool FolderWatcher::start(std::string& error) {
    if (wake_[0] < 0) {
        error = why("the folder can't be watched");
        return false;
    }
#ifdef __linux__
    if (polling_.empty() && isShared(path_)) {
        poll("it is on a drive that other computers change too");
    }
    if (polling_.empty()) {
        events_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (events_ < 0) {
            poll(std::strerror(errno));
        }
    }
#else
    if (polling_.empty()) {
        poll("this system isn't asked yet");
    }
#endif
    return look(last_, error);
}

bool FolderWatcher::list(Files& files, std::string& error) {
    files.clear();
    const auto began = std::chrono::steady_clock::now();
    const ProjectFolder::ListResult result = folder_.list(env_, stopped_, [&files](const remote::Listed& file) { files[file.path] = file; });
    took_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    error = result.error;
    // Without git all that it ignores would look new.
    if (error.empty() && git_ && !result.git) {
        error = result.note;
    }
    git_ = git_ || result.git;
    return error.empty() && !stopped_;
}

bool FolderWatcher::look(Files& files, std::string& error) {
    constexpr int kTries = 5;
    for (int i = 0; i < kTries; ++i) {
        if (!list(files, error)) {
            return false;
        }
        if (events_ < 0) {
            return true;
        }
        bool more = foldersChanged_;
        for (auto it = files.begin(); it != files.end() && !more; ++it) {
            more = watched_.count(parentOf(it->first)) == 0;
        }
        foldersChanged_ = false;
        // In a folder that wasn't watched yet something may have happened since it was listed.
        if (!more || follow(foldersOf(files)) == 0) {
            return true;
        }
    }
    return true;   // it changes all the time: there will be more events
}

// Those with files of the project, and the others that git doesn't ignore: a file may come into them.
std::set<std::string> FolderWatcher::foldersOf(const Files& files) {
    std::set<std::string> folders{std::string()};
    std::set<std::string> modules;
    for (const auto& [path, file] : files) {
        if (file.kind == remote::Listed::Kind::Module) {
            modules.insert(path);
        }
        for (std::string folder = parentOf(path); !folder.empty() && folders.insert(folder).second; folder = parentOf(folder)) {
        }
    }
    Folder root;
    if (!root.openExisting(path_)) {
        return folders;
    }
    std::vector<std::string> open(folders.begin(), folders.end());
    while (!open.empty() && !stopped_ && folders.size() < kMaxFolders) {
        std::string candidates;
        for (const std::string& folder : open) {
            std::string name;
            const int inside = root.parentOf(folder.empty() ? "x" : folder + "/x", name, false);
            DIR* all = inside < 0 ? nullptr : ::fdopendir(inside);
            if (all == nullptr) {
                if (inside >= 0) {
                    ::close(inside);
                }
                continue;
            }
            while (const dirent* entry = ::readdir(all)) {
                const std::string one = entry->d_name;
                const std::string path = (folder.empty() ? "" : folder + "/") + one;
                struct stat info {};
                if (one == "." || one == ".." || (entry->d_type != DT_DIR && entry->d_type != DT_UNKNOWN) || !remote::safeInFolder(path) || folders.count(path) != 0 ||
                    modules.count(path) != 0 || (!git_ && remote::leftOutFolder(one)) ||
                    (entry->d_type == DT_UNKNOWN && (::fstatat(::dirfd(all), one.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(info.st_mode))) ||
                    ::fstatat(::dirfd(all), (one + "/CMakeCache.txt").c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
                    continue;
                }
                candidates += path + '\0';
            }
            ::closedir(all);
        }
        open.clear();
        std::string found;
        if (candidates.empty() || (git_ && !folder_.ignored(env_, stopped_, candidates, found))) {
            break;
        }
        std::set<std::string> ignored;
        for (std::size_t at = 0, end = 0; (end = found.find('\0', at)) != std::string::npos; at = end + 1) {
            ignored.insert(found.substr(at, end - at));
        }
        for (std::size_t at = 0, end = 0; (end = candidates.find('\0', at)) != std::string::npos; at = end + 1) {
            const std::string path = candidates.substr(at, end - at);
            if (ignored.count(path) == 0 && folders.insert(path).second) {
                open.push_back(path);
            }
        }
    }
    return folders;
}

std::size_t FolderWatcher::follow(const std::set<std::string>& folders) {
    std::size_t added = 0;
#ifdef __linux__
    constexpr std::uint32_t kEvents = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR |
                                      IN_DONT_FOLLOW | IN_EXCL_UNLINK;
    // All of them again: a folder that was moved away keeps its watch, and another may have its name. For the same one it changes nothing.
    std::set<int> now;
    watched_.clear();
    for (const std::string& folder : folders) {
        const int watch = ::inotify_add_watch(events_, (folder.empty() ? path_ : path_ + "/" + folder).c_str(), kEvents);
        if (watch < 0) {
            if (errno == ENOSPC || errno == ENOMEM) {
                poll("the system has no more watches (fs.inotify.max_user_watches)");
                return 1;   // what was watched isn't any more
            }
            continue;   // gone, or it can't be read
        }
        now.insert(watch);
        watched_.insert(folder);
        added += watches_.count(watch) == 0 ? 1 : 0;
    }
    for (const int watch : watches_) {
        if (now.count(watch) == 0) {
            ::inotify_rm_watch(events_, watch);
        }
    }
    watches_ = std::move(now);
#else
    (void)folders;
#endif
    return added;
}

bool FolderWatcher::drain() {
    bool any = false;
#ifdef __linux__
    alignas(inotify_event) char buffer[65536];
    for (;;) {
        const ssize_t got = events_ < 0 ? 0 : ::read(events_, buffer, sizeof(buffer));
        if (got <= 0) {
            return any;
        }
        for (ssize_t at = 0; at < got;) {
            const inotify_event* event = reinterpret_cast<const inotify_event*>(buffer + at);
            at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
            const std::string name = event->len > 0 ? event->name : "";
            if ((event->mask & IN_IGNORED) != 0) {
                watches_.erase(event->wd);   // the folder is gone; its number isn't used again
                foldersChanged_ = true;
                continue;
            }
            if (name.rfind(remote::kFreshFile, 0) == 0) {
                continue;   // our own, until it takes a file's place
            }
            any = true;
            foldersChanged_ = foldersChanged_ || (event->mask & (IN_Q_OVERFLOW | IN_DELETE_SELF | IN_MOVE_SELF)) != 0 || name == ".gitignore" ||
                              ((event->mask & IN_ISDIR) != 0 && (event->mask & IN_ATTRIB) == 0);
        }
    }
#endif
    return any;
}

bool FolderWatcher::wait(std::chrono::milliseconds time) {
    const auto until = std::chrono::steady_clock::now() + time;
    const bool forever = time.count() < 0;
    while (!stopped_) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (!forever && left.count() <= 0) {
            return false;
        }
        pollfd files[] = {{wake_[0], POLLIN, 0}, {events_, POLLIN, 0}};
        const int ready = ::poll(files, events_ < 0 ? 1 : 2, forever ? -1 : static_cast<int>(left.count()));
        if (ready > 0 && files[1].revents != 0 && events_ >= 0 && drain()) {
            return true;
        }
    }
    return false;
}

bool FolderWatcher::next(std::vector<remote::Listed>& changes) {
    changes.clear();
    while (!stopped_) {
        const std::chrono::milliseconds pause = took_ * kPause;
        if (events_ >= 0 && !again_) {
            if (!wait(std::chrono::milliseconds(-1))) {
                break;
            }
            const auto first = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - first < kLongest && wait(kQuiet)) {
            }
        } else {
            const auto until = std::chrono::steady_clock::now() + (pause > kPoll ? pause : kPoll);
            while (!stopped_ && std::chrono::steady_clock::now() < until) {
                wait(std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()) + std::chrono::milliseconds(1));
            }
        }
        if (stopped_) {
            break;
        }
        Files now;
        std::string error;
        again_ = !look(now, error);
        if (again_) {
            foldersChanged_ = true;
            continue;   // git was busy, or the folder is away for a moment: nothing is said to be gone
        }
        for (const auto& [path, file] : now) {
            const auto before = last_.find(path);
            if (before == last_.end() || before->second.stamp != file.stamp || before->second.kind != file.kind) {
                changes.push_back(file);
            }
        }
        for (const auto& [path, file] : last_) {
            if (now.count(path) == 0) {
                remote::Listed gone;
                gone.kind = remote::Listed::Kind::Gone;
                gone.stamp = file.stamp;
                gone.path = path;
                changes.push_back(gone);
            }
        }
        last_ = std::move(now);
        if (!changes.empty()) {
            return true;
        }
        const auto until = std::chrono::steady_clock::now() + pause;
        while (events_ >= 0 && !stopped_ && std::chrono::steady_clock::now() < until) {
            pollfd wake{wake_[0], POLLIN, 0};   // the events wait
            ::poll(&wake, 1, static_cast<int>(pause.count()));
        }
    }
    return false;
}

WatchJob::WatchJob(remote::Link& link, const remote::Message& request, const build::Environment& env)
    : Job(link, request.channel), path_(request.text("path")), watcher_(path_, env) {
    worker_ = std::thread(&WatchJob::run, this);
}

WatchJob::~WatchJob() {
    kill();
    worker_.join();
}

bool WatchJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
    }
    return true;
}

void WatchJob::run() {
    std::string real;
    std::string error = openProblem(path_, real);
    if (error.empty() && watcher_.start(error)) {
        mcp::ResultBuilder fields;
        fields.str("polling", watcher_.polling());
        link_.send(channel_, "watching", mcp::toJsonText(fields.finish()));
        std::vector<remote::Listed> changes;
        std::string told = watcher_.polling();
        bool there = true;
        while (there && watcher_.next(changes)) {
            std::string text;
            for (const remote::Listed& file : changes) {
                text += file.text();
                if (text.size() >= kPiece) {
                    there = there && link_.sendData(channel_, "data", text.data(), text.size());
                    text.clear();
                }
            }
            mcp::ResultBuilder now;
            now.str("polling", watcher_.polling() == told ? std::string() : watcher_.polling());
            told = watcher_.polling();
            there = there && (text.empty() || link_.sendData(channel_, "data", text.data(), text.size())) && link_.send(channel_, "changed", mcp::toJsonText(now.finish()));
        }
    }
    mcp::ResultBuilder fields(error.empty());
    if (!error.empty()) {
        fields.str("error", error);
    }
    end(mcp::toJsonText(fields.finish()));
}

} // namespace agent
