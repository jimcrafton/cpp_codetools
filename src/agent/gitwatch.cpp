#include "gitwatch.h"

#include "watch.h"

#include <mcp/json.h>

#include <cerrno>
#include <cstring>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/inotify.h>
#endif

namespace agent {

namespace {

bool endsWith(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// Says nothing new: what is stored, and git at work.
bool isNoise(const std::string& name) {
    return name == "." || name == ".." || name == "objects" || name == "logs" || name == "lfs" || endsWith(name, ".lock");
}

std::set<std::string> foldersIn(const remote::Message& request) {
    std::set<std::string> folders;
    const json5::value given = request.field("folders");
    if (given.is_array()) {
        for (const auto& one : json5::array_view(given)) {
            const std::string folder = one.get_c_str("");
            if (!folder.empty() && folder[0] == '/') {
                folders.insert(folder);
            }
        }
    }
    return folders;
}

} // namespace

GitWatcher::GitWatcher(std::set<std::string> folders, bool polling) : folders_(std::move(folders)), polling_(polling) {
    if (::pipe(wake_) == 0) {
        for (const int end : wake_) {
            ::fcntl(end, F_SETFD, FD_CLOEXEC);
        }
    }
}

GitWatcher::~GitWatcher() {
    for (const int file : {wake_[0], wake_[1], events_}) {
        if (file >= 0) {
            ::close(file);
        }
    }
}

void GitWatcher::stop() {
    if (!stopped_.exchange(true) && wake_[1] >= 0) {
        const char byte = 0;
        [[maybe_unused]] const ssize_t wrote = ::write(wake_[1], &byte, 1);   // never read: every wait ends from now on
    }
}

bool GitWatcher::start(std::string& error) {
    if (wake_[0] < 0 || folders_.empty()) {
        error = "the repository can't be watched";
        return false;
    }
    for (const std::string& folder : folders_) {
        struct stat info {};
        if (::stat(folder.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
            error = folder + ": " + std::strerror(errno != 0 ? errno : ENOTDIR);
            return false;
        }
        polling_ = polling_ || isShared(folder);
    }
#ifdef __linux__
    if (!polling_) {
        events_ = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    }
#endif
    polling_ = events_ < 0;
    last_ = look();
    return true;
}

std::string GitWatcher::look() {
    std::string text;
    std::vector<std::string> open(folders_.begin(), folders_.end());
    for (std::size_t at = 0; at < open.size() && at < kMaxFolders && !stopped_; ++at) {
        const std::string folder = open[at];
#ifdef __linux__
        // Before it is read. For a folder that is watched already it changes nothing.
        if (events_ >= 0 && ::inotify_add_watch(events_, folder.c_str(), IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ONLYDIR) < 0 &&
            (errno == ENOSPC || errno == ENOMEM)) {
            ::close(events_);
            events_ = -1;
            polling_ = true;
        }
#endif
        DIR* all = ::opendir(folder.c_str());
        if (all == nullptr) {
            continue;
        }
        const bool top = folders_.count(folder) != 0;
        while (const dirent* entry = ::readdir(all)) {
            const std::string name = entry->d_name;
            struct stat info {};
            if (isNoise(name) || ::fstatat(::dirfd(all), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
                continue;
            }
#ifdef __APPLE__
            const timespec& time = info.st_mtimespec;
#else
            const timespec& time = info.st_mtim;
#endif
            text += folder + "/" + name + " " + std::to_string(info.st_ino) + " " + std::to_string(info.st_size) + " " + std::to_string(time.tv_sec) + "." +
                    std::to_string(time.tv_nsec) + "\n";
            if (S_ISDIR(info.st_mode) && (!top || name == "refs")) {
                open.push_back(folder + "/" + name);
            }
        }
        ::closedir(all);
    }
    return text;
}

bool GitWatcher::wait(std::chrono::milliseconds time) {
    pollfd files[] = {{wake_[0], POLLIN, 0}, {events_, POLLIN, 0}};
    const int ready = ::poll(files, events_ < 0 ? 1 : 2, static_cast<int>(time.count()));
    if (stopped_ || ready <= 0 || events_ < 0) {
        return false;
    }
    char buffer[65536];
    while (::read(events_, buffer, sizeof(buffer)) > 0) {   // which one doesn't matter: look() compares
    }
    return true;
}

bool GitWatcher::next() {
    while (!stopped_) {
        if (events_ < 0) {
            wait(kPoll);
        } else if (wait(std::chrono::milliseconds(-1))) {
            const auto first = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - first < kLongest && wait(kQuiet)) {
            }
        }
        std::string now = stopped_ ? std::string() : look();
        if (!stopped_ && now != last_) {
            last_ = std::move(now);
            return true;
        }
    }
    return false;
}

GitWatchJob::GitWatchJob(remote::Link& link, const remote::Message& request) : Job(link, request.channel), watcher_(foldersIn(request)) {
    worker_ = std::thread(&GitWatchJob::run, this);
}

GitWatchJob::~GitWatchJob() {
    kill();
    worker_.join();
}

bool GitWatchJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
    }
    return true;
}

void GitWatchJob::run() {
    std::string error;
    if (watcher_.start(error)) {
        link_.send(channel_, "watching");
        while (watcher_.next() && link_.send(channel_, "changed")) {
        }
    }
    mcp::ResultBuilder fields(error.empty());
    if (!error.empty()) {
        fields.str("error", error);
    }
    end(mcp::toJsonText(fields.finish()));
}

} // namespace agent
