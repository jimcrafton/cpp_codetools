#include "ask.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace agent {

namespace {

constexpr char kAnswered = '\x01';   // before the answer; nothing: the user didn't say
constexpr const char* kSocketName = "/s";

bool addressOf(const std::string& path, sockaddr_un& address) {
    address = {};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) {
        return false;
    }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    return true;
}

bool sendAll(int socket, const std::string& text) {
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL;
#else
    constexpr int kFlags = 0;   // a Mac: main() ignores SIGPIPE
#endif
    for (std::size_t at = 0; at < text.size();) {
        const ssize_t sent = ::send(socket, text.data() + at, text.size() - at, kFlags);
        if (sent <= 0 && errno != EINTR) {
            return false;
        }
        at += sent > 0 ? static_cast<std::size_t>(sent) : 0;
    }
    return true;
}

// Up to the other side's end. False: too long, too late or broken.
bool readAll(int socket, std::size_t most, std::string& text) {
    char buffer[1024];
    for (;;) {
        const ssize_t got = ::recv(socket, buffer, sizeof(buffer), 0);
        if (got == 0) {
            return true;
        }
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        text.append(buffer, static_cast<std::size_t>(got));
        if (text.size() > most) {
            return false;
        }
    }
}

std::string parentOf(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

} // namespace

int askForThem(const std::string& socketPath, const std::string& prompt) {
    sockaddr_un address{};
    const int socket = addressOf(socketPath, address) ? ::socket(AF_UNIX, SOCK_STREAM, 0) : -1;
    if (socket < 0 || ::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        std::fprintf(stderr, "codetools_agent: codetools can't be asked\n");
        return 1;
    }
    std::string answer;
    if (!sendAll(socket, prompt.substr(0, Questions::kMaxPrompt)) || ::shutdown(socket, SHUT_WR) != 0 || !readAll(socket, Questions::kMaxAnswer + 1, answer) || answer.empty() ||
        answer[0] != kAnswered) {
        return 1;   // git stops asking
    }
    answer = answer.substr(1) + "\n";
    return std::fwrite(answer.data(), 1, answer.size(), stdout) == answer.size() && std::fflush(stdout) == 0 ? 0 : 1;
}

Questions::Questions(const build::Process& command, Asked asked) : command_(command), asked_(std::move(asked)) {}

Questions::~Questions() {
    close();
}

bool Questions::open(const std::string& program, build::Environment& env) {
    const std::string beside = parentOf(parentOf(program));
    if (program.empty() || program[0] != '/' || beside.empty() || ::pipe(wake_) != 0) {
        return false;
    }
    std::string folder = beside + "/ask-XXXXXX";   // mkdtemp: for the user alone
    sockaddr_un address{};
    if (!addressOf(folder + kSocketName, address) || ::mkdtemp(folder.data()) == nullptr) {
        return false;
    }
    folder_ = folder;
    addressOf(folder + kSocketName, address);
    listener_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    for (const int file : {listener_, wake_[0], wake_[1]}) {
        ::fcntl(file, F_SETFD, FD_CLOEXEC);
    }
    if (listener_ < 0 || ::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listener_, 8) != 0) {
        removeFiles();
        return false;
    }
    env["GIT_ASKPASS"] = program;
    env["SSH_ASKPASS"] = program;
    env["SSH_ASKPASS_REQUIRE"] = "force";
    env.emplace("DISPLAY", ":0");   // ssh before 8.4 asks a program only when there is one
    env[kAskVariable] = folder + kSocketName;
    thread_ = std::thread(&Questions::serve, this);
    return true;
}

void Questions::serve() {
    for (;;) {
        pollfd files[] = {{wake_[0], POLLIN, 0}, {listener_, POLLIN, 0}};
        if (::poll(files, 2, -1) < 0 && errno != EINTR) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closing_) {
                return;
            }
        }
        if ((files[1].revents & POLLIN) == 0) {
            continue;
        }
        const int client = ::accept(listener_, nullptr, nullptr);
        if (client >= 0) {
            ::fcntl(client, F_SETFD, FD_CLOEXEC);
            one(client);
            ::close(client);
        }
    }
}

bool Questions::isTheirs(int client) const {
#if defined(__linux__)
    ucred peer{};
    socklen_t size = sizeof(peer);
    return ::getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == ::getuid() && command_.contains(static_cast<unsigned long>(peer.pid));
#elif defined(LOCAL_PEERPID)
    uid_t user = 0;
    gid_t group = 0;
    pid_t pid = 0;
    socklen_t size = sizeof(pid);
    return ::getpeereid(client, &user, &group) == 0 && user == ::getuid() && ::getsockopt(client, SOL_LOCAL, LOCAL_PEERPID, &pid, &size) == 0 &&
           command_.contains(static_cast<unsigned long>(pid));
#else
    (void)client;
    return false;
#endif
}

void Questions::one(int client) {
    if (!isTheirs(client)) {
        return;
    }
    const timeval longest{kPromptSeconds, 0};
    ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &longest, sizeof(longest));
    std::string prompt;
    if (!readAll(client, kMaxPrompt, prompt) || prompt.empty()) {
        return;
    }
    std::uint32_t id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = ++id_;
        answered_ = false;
        answer_.reset();
    }
    asked_(id, prompt);
    std::optional<std::string> answer;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [this]() { return answered_ || closing_; });
        answer = std::move(answer_);
        answer_.reset();
    }
    if (answer) {
        sendAll(client, kAnswered + *answer);
    }
}

void Questions::answer(std::uint32_t id, const std::optional<std::string>& text) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (id != id_ || answered_) {
            return;
        }
        answered_ = true;
        answer_ = text && text->size() <= kMaxAnswer ? text : std::nullopt;
    }
    changed_.notify_all();
}

void Questions::removeFiles() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!folder_.empty()) {
        ::unlink((folder_ + kSocketName).c_str());
        ::rmdir(folder_.c_str());
        folder_.clear();
    }
}

void Questions::close() {
    removeFiles();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closing_ = true;
    }
    changed_.notify_all();
    if (wake_[1] >= 0) {
        const char byte = 0;
        [[maybe_unused]] const ssize_t wrote = ::write(wake_[1], &byte, 1);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    for (int* file : {&listener_, &wake_[0], &wake_[1]}) {
        if (*file >= 0) {
            ::close(*file);
            *file = -1;
        }
    }
}

} // namespace agent
