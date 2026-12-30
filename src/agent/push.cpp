#include "push.h"

#include <remote/sha256.h>

#include <mcp/json.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace agent {

namespace {

constexpr int kFolderFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
constexpr const char* kNewFile = ".codetools-new";   // what is being written, beside its place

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

} // namespace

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

PushJob::PushJob(remote::Link& link, const remote::Message& request) : Job(link, request.channel), work_(request.text("work")), area_(request.text("area")) {
    worker_ = std::thread(&PushJob::run, this);
}

PushJob::~PushJob() {
    kill();
    worker_.join();
    for (const int file : {records_, lock_}) {
        if (file >= 0) {
            ::close(file);
        }
    }
}

void PushJob::kill() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed_ = true;
    }
    changed_.notify_all();
}

bool PushJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (message.type == "listed") {
            listed_ = true;
        } else if (message.type == "data") {
            input_ += message.data;
        }
    }
    changed_.notify_all();
    return message.type != "data";
}

std::string PushJob::take(std::size_t size) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this]() { return killed_ || !input_.empty(); });
    if (killed_) {
        return {};
    }
    std::string piece = input_.substr(0, size);
    input_.erase(0, piece.size());
    lock.unlock();
    link_.consumed(channel_, piece.size());
    return piece;
}

bool PushJob::takeList(std::string& list) {
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [this]() { return killed_ || !input_.empty() || listed_; });
        if (killed_) {
            return false;
        }
        if (input_.empty()) {
            return true;
        }
        const std::size_t size = input_.size();
        list += input_;
        input_.clear();
        lock.unlock();
        link_.consumed(channel_, size);
        if (list.size() > kMaxList) {
            return false;
        }
    }
}

bool PushJob::prepare(std::string& error) {
    if (!remote::safeName(work_) || !remote::safeRelative(area_)) {
        error = "a work folder with that name can't be made";
        return false;
    }
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] != '/' || !home_.open(home, ".codetools/work/" + work_) || !files_.open(std::string(home) + "/.codetools/work/" + work_, area_)) {
        error = why("the work folder can't be made");
        return false;
    }
    lock_ = ::openat(home_.descriptor(), "lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock_ < 0 || ::flock(lock_, LOCK_EX | LOCK_NB) != 0) {
        error = errno == EWOULDBLOCK ? "another push to the same folder is running" : why("the work folder can't be locked");
        return false;
    }
    if (!readRecords()) {
        error = why("the list of the files sent before can't be read");
        return false;
    }
    return true;
}

// One entry per change, the last one of a file counts: "= <x|-> <sum> <size> <modified> <path>\0", or "- <path>\0" for one that is gone.
bool PushJob::readRecords() {
    std::string name = "sent-" + area_;
    for (char& c : name) {
        c = c == '/' ? '+' : c;
    }
    std::string text;
    const int old = ::openat(home_.descriptor(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (old < 0 && errno != ENOENT) {
        return false;
    }
    std::string buffer(256u * 1024u, '\0');
    for (ssize_t got = 0; old >= 0 && ((got = ::read(old, buffer.data(), buffer.size())) > 0 || (got < 0 && errno == EINTR));) {
        text.append(buffer, 0, got > 0 ? static_cast<std::size_t>(got) : 0);
    }
    if (old >= 0) {
        ::close(old);
    }
    std::size_t entries = 0;
    for (std::size_t at = 0, end = 0; (end = text.find('\0', at)) != std::string::npos; at = end + 1, ++entries) {
        const std::string entry = text.substr(at, end - at);
        if (entry.rfind("- ", 0) == 0) {
            known_.erase(entry.substr(2));
            continue;
        }
        char executable = 0;
        char sum[65] = {};
        unsigned long long size = 0;
        long long modified = 0;
        int path = 0;
        if (std::sscanf(entry.c_str(), "= %c %64s %llu %lld%n", &executable, sum, &size, &modified, &path) == 4 && remote::safeRelative(entry.substr(static_cast<std::size_t>(path) + 1))) {
            known_[entry.substr(static_cast<std::size_t>(path) + 1)] = {executable == 'x', sum, static_cast<std::size_t>(size), modified};
        }
    }
    // Written new when it has grown, then only added to: what was sent counts even when the connection is lost right after.
    const bool grown = entries > 2 * known_.size() + 100;
    const std::string fresh = name + ".new";
    records_ = ::openat(home_.descriptor(), grown ? fresh.c_str() : name.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | (grown ? O_TRUNC : 0), 0600);
    if (records_ < 0) {
        return false;
    }
    if (grown) {
        for (const auto& [path, now] : known_) {
            if (!record(path, &now)) {
                return false;
            }
        }
        return ::renameat(home_.descriptor(), fresh.c_str(), home_.descriptor(), name.c_str()) == 0;
    }
    return true;
}

bool PushJob::record(const std::string& path, const Record* now) {
    const std::string entry = now == nullptr ? "- " + path
                                             : std::string("= ") + (now->executable ? "x " : "- ") + now->sum + " " + std::to_string(now->size) + " " +
                                                   std::to_string(now->modified) + " " + path;
    return writeAll(records_, entry.c_str(), entry.size() + 1);
}

PushJob::Is PushJob::look(const std::string& path, const std::string& sum, const Record* known, Record& now) const {
    std::string name;
    const int folder = files_.parentOf(path, name, false);
    if (folder < 0) {
        if (errno == ENOENT) {
            return Is::Missing;
        }
        // Something else is where a folder of ours was, or is to be. A file of ours goes first; when it changed, it is the conflict itself.
        for (std::size_t end = path.find('/'); end != std::string::npos; end = path.find('/', end + 1)) {
            if (known_.count(path.substr(0, end)) != 0) {
                return Is::Missing;
            }
        }
        return Is::Other;
    }
    struct stat info {};
    const bool there = ::fstatat(folder, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0;
    const int error = errno;
    Is is = Is::Other;
    if (!there) {
        is = error == ENOENT ? Is::Missing : Is::Other;
    } else if (S_ISREG(info.st_mode)) {
        now.executable = (info.st_mode & S_IXUSR) != 0;
        now.size = static_cast<std::size_t>(info.st_size);
        now.modified = modifiedAt(info);
        if (known != nullptr && known->size == now.size && known->modified == now.modified) {
            now.sum = known->sum;
        } else {
            const int file = ::openat(folder, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            now.sum = file < 0 ? std::string() : sumOf(file);
            if (file >= 0) {
                ::close(file);
            }
        }
        is = !now.sum.empty() && now.sum == sum ? Is::Same : Is::Other;
    }
    ::close(folder);
    return is;
}

bool PushJob::plan(const std::string& list, std::string& error) {
    std::set<std::string> wanted;
    for (std::size_t at = 0; at < list.size();) {
        remote::Wanted file;
        if (!remote::Wanted::read(list, at, file) || !wanted.insert(file.path).second) {
            error = "the list of files can't be read";
            return false;
        }
        const auto known = known_.find(file.path);
        const Record* before = known == known_.end() ? nullptr : &known->second;
        Record now;
        switch (look(file.path, file.sum, before, now)) {
        case Is::Missing:
            send_.push_back(file);
            break;
        case Is::Same:
            if (now.executable != file.executable) {
                send_.push_back(file);
            } else if (before == nullptr || before->sum != now.sum || before->modified != now.modified) {
                known_[file.path] = now;   // it is what we want, whoever wrote it: ours from now on
                if (!record(file.path, &now)) {
                    error = why("the list of the files sent can't be written");
                    return false;
                }
            }
            break;
        case Is::Other: {
            // Ours, and as we left it? Or a folder of ours that becomes a file.
            const bool ours = before != nullptr && !now.sum.empty() && now.sum == before->sum;
            const auto inside = known_.lower_bound(file.path + "/");
            const bool folder = now.sum.empty() && inside != known_.end() && inside->first.rfind(file.path + "/", 0) == 0;
            if (ours || folder) {
                send_.push_back(file);
            } else {
                conflicts_.push_back(file.path);
            }
            break;
        }
        }
    }
    for (const auto& [path, before] : known_) {
        if (wanted.count(path) != 0) {
            continue;
        }
        Record now;
        const Is is = look(path, before.sum, &before, now);
        if (is == Is::Other) {
            conflicts_.push_back(path);
        } else {
            remove_.push_back(path);
        }
    }
    return true;
}

bool PushJob::write(const remote::Wanted& file, std::string& error) {
    std::string name;
    const int folder = files_.parentOf(file.path, name, true);
    if (folder < 0) {
        error = why(file.path + " can't be written");
        return false;
    }
    const std::string fresh = name.substr(0, 200) + kNewFile;
    ::unlinkat(folder, fresh.c_str(), 0);
    const int out = ::openat(folder, fresh.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, file.executable ? 0777 : 0666);
    bool ok = out >= 0;
    if (!ok) {
        error = why(file.path + " can't be written");
    }
    remote::Sha256 sum;
    for (std::size_t left = file.size; ok && left > 0;) {
        const std::string piece = take(left);
        if (piece.empty()) {
            error = "stopped";
            ok = false;
        } else if (!writeAll(out, piece.data(), piece.size())) {
            error = why(file.path + " can't be written");
            ok = false;
        }
        sum.add(piece.data(), piece.size());
        left -= piece.size();
    }
    if (ok && sum.finish() != file.sum) {
        error = file.path + " changed while it was sent";
        ok = false;
    }
    struct stat info {};
    ok = ok && ::fstat(out, &info) == 0;
    if (out >= 0) {
        ::close(out);
    }
    if (ok && ::renameat(folder, fresh.c_str(), folder, name.c_str()) != 0) {
        error = why(file.path + " can't be written");
        ok = false;
    }
    if (!ok) {
        ::unlinkat(folder, fresh.c_str(), 0);
    }
    ::close(folder);
    if (ok) {
        const Record now{file.executable, file.sum, file.size, modifiedAt(info)};
        if (!record(file.path, &now)) {
            error = why("the list of the files sent can't be written");
            return false;
        }
    }
    return ok;
}

void PushJob::tell(const char* what, const std::vector<std::string>& paths) {
    std::string text;
    for (const std::string& path : paths) {
        text += path;
        text += '\0';
    }
    link_.sendData(channel_, "data", text.data(), text.size(), std::string("{\"what\":\"") + what + "\"}");
}

void PushJob::run() {
    std::string error;
    std::string list;
    if (prepare(error)) {
        if (!takeList(list)) {
            error = "stopped";
        } else if (plan(list, error)) {
            std::vector<std::string> send;
            for (const remote::Wanted& file : send_) {
                send.push_back(file.path);
            }
            tell("send", send);
            tell("conflict", conflicts_);
            tell("delete", remove_);
            link_.send(channel_, "plan", "{\"send\":" + std::to_string(send_.size()) + ",\"conflicts\":" + std::to_string(conflicts_.size()) + ",\"remove\":" +
                                             std::to_string(remove_.size()) + "}");
            if (!conflicts_.empty()) {
                send_.clear();
                remove_.clear();
                error = "files changed on the host";
            }
        }
    }
    if (error.empty()) {
        // First: a file may take the place of a folder, or the other way round.
        for (const std::string& path : remove_) {
            if (!files_.remove(path) || !record(path, nullptr)) {
                error = why(path + " can't be deleted");
                break;
            }
        }
        for (const remote::Wanted& file : send_) {
            if (!error.empty() || !write(file, error)) {
                break;
            }
        }
    }
    mcp::ResultBuilder fields(error.empty());
    if (error.empty()) {
        fields.num("sent", static_cast<double>(send_.size())).num("removed", static_cast<double>(remove_.size()));
    } else {
        fields.str("error", error);
    }
    end(mcp::toJsonText(fields.finish()));
}

} // namespace agent
