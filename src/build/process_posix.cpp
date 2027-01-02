// build::Process for Linux and macOS (process.cpp is Windows).
#include "build/process.h"

#include "lines.h"
#include "text.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace build {

bool NoCaseLess::operator()(const std::string& a, const std::string& b) const {
    return a < b;
}

Environment currentEnvironment() {
    Environment env;
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        const std::string text(*entry);
        const std::size_t equals = text.find('=');
        if (equals != std::string::npos && equals > 0) {
            env[text.substr(0, equals)] = text.substr(equals + 1);
        }
    }
    return env;
}

std::filesystem::path findOnPath(const std::string& exe, const Environment& env) {
    const auto it = env.find("PATH");
    const std::string path = it == env.end() ? "/usr/local/bin:/usr/bin:/bin" : it->second;
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = path.find(':', at) == std::string::npos ? path.size() : path.find(':', at);
        const std::string folder = path.substr(at, end - at);
        at = end + 1;
        if (folder.empty() || folder[0] != '/') {   // not the current folder
            continue;
        }
        const std::string file = folder + "/" + exe;
        struct stat info {};
        if (::stat(file.c_str(), &info) == 0 && S_ISREG(info.st_mode) && ::access(file.c_str(), X_OK) == 0) {
            return file;
        }
    }
    return {};
}

namespace {

constexpr int kPollMs = 15;
constexpr int kLowPriority = 5;       // added to the child's niceness
constexpr const char* kRunVariable = "CODETOOLS_RUN";
#ifdef __APPLE__
constexpr bool kOwnSession = true;    // how a run's processes are found there: ninja puts each command in a group of its own
#else
constexpr bool kOwnSession = false;
#endif

class File {
public:
    File() = default;
    explicit File(int fd) : fd_(fd) {}
    ~File() { reset(); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }
    void reset(int fd = -1) {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

std::string lastError(const std::string& what, int code) {
    return what + ": " + std::strerror(code);
}

// Neither end is inherited: the child makes its own copies.
bool makePipe(File& read, File& write) {
    int ends[2];
    if (::pipe(ends) != 0) {
        return false;
    }
    read.reset(ends[0]);
    write.reset(ends[1]);
    return ::fcntl(ends[0], F_SETFD, FD_CLOEXEC) == 0 && ::fcntl(ends[1], F_SETFD, FD_CLOEXEC) == 0;
}

std::vector<char*> pointers(std::vector<std::string>& words) {
    std::vector<char*> out;
    for (std::string& word : words) {
        out.push_back(word.data());
    }
    out.push_back(nullptr);
    return out;
}

// In the child, between fork and exec: only calls that are safe there.
[[noreturn]] void becomeProgram(const char* file, char* const* args, char* const* env, const char* folder, bool lowPriority, bool terminal, int in, int out, int err, int report) {
    int failed = 0;
    if (!terminal && !kOwnSession) {
        ::setpgid(0, 0);
    } else if (::setsid() < 0 || (terminal && ::ioctl(in, TIOCSCTTY, 0) != 0)) {   // a session of its own (and so a group), and the terminal is that session's
        failed = errno;
    }
    if (lowPriority && ::nice(kLowPriority) == -1) {
        // it runs at our priority
    }
    sigset_t none;
    sigemptyset(&none);   // a macro on a Mac: no ::
    ::sigprocmask(SIG_SETMASK, &none, nullptr);
    for (const int signal : {SIGPIPE, SIGHUP, SIGINT, SIGTERM, SIGCHLD}) {
        ::signal(signal, SIG_DFL);
    }
    // Above the three first: a copy must not replace one that is still needed.
    const int from[3] = {::fcntl(in, F_DUPFD_CLOEXEC, 3), ::fcntl(out, F_DUPFD_CLOEXEC, 3), ::fcntl(err, F_DUPFD_CLOEXEC, 3)};
    const int status = ::fcntl(report, F_DUPFD_CLOEXEC, 3);
    for (int i = 0; i < 3 && failed == 0; ++i) {
        if (from[i] < 0 || ::dup2(from[i], i) < 0) {
            failed = errno;
        }
    }
    if (failed == 0 && folder != nullptr && ::chdir(folder) != 0) {
        failed = errno;
    }
    if (failed == 0) {
        ::execve(file, args, env);
        failed = errno;
    }
    if (::write(status, &failed, sizeof(failed)) < 0) {
        ::_exit(126);
    }
    ::_exit(127);
}

// The programs that a Process waits for: nobody else may.
std::mutex gWaitedMutex;
std::set<pid_t> gWaited;

void forget(pid_t pid) {
    std::lock_guard<std::mutex> lock(gWaitedMutex);
    gWaited.erase(pid);
}

#ifdef __linux__
std::vector<pid_t> ourChildren() {
    std::vector<pid_t> found;
    DIR* folder = ::opendir("/proc");
    if (folder == nullptr) {
        return found;
    }
    while (const dirent* entry = ::readdir(folder)) {
        const pid_t pid = static_cast<pid_t>(std::atoi(entry->d_name));
        if (pid <= 0) {
            continue;
        }
        File file(::open(("/proc/" + std::string(entry->d_name) + "/stat").c_str(), O_RDONLY | O_CLOEXEC));
        char text[1024] = {};
        const ssize_t got = file.get() < 0 ? 0 : ::read(file.get(), text, sizeof(text) - 1);
        // pid (name) state parent: the name may hold anything, so from the last ')'
        const char* close = got > 0 ? std::strrchr(text, ')') : nullptr;
        char state = 0;
        int parent = 0;
        if (close != nullptr && std::sscanf(close + 1, " %c %d", &state, &parent) == 2 && parent == ::getpid()) {
            found.push_back(pid);
        }
    }
    ::closedir(folder);
    return found;
}
#endif

struct Stream {
    int pipe = -1;
    LineReader lines;
    std::function<void(const char*, std::size_t)> raw;   // set: gets the bytes instead of `lines`
    bool done = false;

    // Something is there, or the end.
    void read() {
        char buffer[65536];
        const ssize_t got = ::read(pipe, buffer, sizeof(buffer));
        if (got < 0 && (errno == EINTR || errno == EAGAIN)) {
            return;
        }
        if (got <= 0) {
            done = true;
        } else if (raw) {
            raw(buffer, static_cast<std::size_t>(got));
        } else {
            lines.add(buffer, static_cast<std::size_t>(got));
        }
    }
};

// The processes of a run, besides its first. Linux: those with this variable in their environment, however far from the first one. A Mac shows nobody
// the environment of its own programs: those in the first one's session. (Not its children's children: a debugger is the parent of what it attaches to.)
std::vector<pid_t> processesOf(const std::string& variable, pid_t first) {
    std::vector<pid_t> found;
#ifdef __linux__
    DIR* folder = ::opendir("/proc");
    if (folder == nullptr) {
        return found;
    }
    while (const dirent* entry = ::readdir(folder)) {
        const pid_t pid = static_cast<pid_t>(std::atoi(entry->d_name));
        if (pid <= 0 || pid == ::getpid()) {
            continue;
        }
        File file(::open(("/proc/" + std::string(entry->d_name) + "/environ").c_str(), O_RDONLY | O_CLOEXEC));
        std::string env(1, '\0');
        char buffer[16384];
        for (ssize_t got = 0; file.get() >= 0 && (got = ::read(file.get(), buffer, sizeof(buffer))) > 0;) {
            env.append(buffer, static_cast<std::size_t>(got));
        }
        if (env.find('\0' + variable + '\0') != std::string::npos) {
            found.push_back(pid);
        }
    }
    ::closedir(folder);
    (void)first;
#elif defined(__APPLE__)
    int mine[4] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, static_cast<int>(::geteuid())};
    std::size_t size = 0;
    if (::sysctl(mine, 4, nullptr, &size, nullptr, 0) != 0) {
        return found;
    }
    std::vector<kinfo_proc> all(size / sizeof(kinfo_proc) + 64);   // more may have started
    size = all.size() * sizeof(kinfo_proc);
    if (::sysctl(mine, 4, all.data(), &size, nullptr, 0) != 0) {
        return found;
    }
    all.resize(size / sizeof(kinfo_proc));
    for (const kinfo_proc& one : all) {
        const pid_t pid = one.kp_proc.p_pid;
        if (pid > 0 && pid != first && one.kp_proc.p_stat != SZOMB && ::getsid(pid) == first) {
            found.push_back(pid);
        }
    }
    (void)variable;
#else
    (void)variable;
    (void)first;
#endif
    return found;
}

winsize cellsOf(TerminalCells size) {
    static constexpr std::size_t kMax = 10000;
    winsize out{};
    out.ws_col = static_cast<unsigned short>(size.columns < 1 ? 1 : size.columns > kMax ? kMax : size.columns);
    out.ws_row = static_cast<unsigned short>(size.rows < 1 ? 1 : size.rows > kMax ? kMax : size.rows);
    return out;
}

} // namespace

bool openTerminal(TerminalCells size, int& master, int& slave, std::string& name, std::string& error) {
    static std::mutex naming;   // ptsname() has one buffer for all
    File ours(::posix_openpt(O_RDWR | O_NOCTTY));
    if (ours.get() < 0 || ::fcntl(ours.get(), F_SETFD, FD_CLOEXEC) != 0 || ::grantpt(ours.get()) != 0 || ::unlockpt(ours.get()) != 0) {
        error = lastError("no terminal can be opened", errno);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(naming);
        const char* const given = ::ptsname(ours.get());
        name = given == nullptr ? "" : given;
    }
    File theirs(name.empty() ? -1 : ::open(name.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC));
    if (theirs.get() < 0) {
        error = lastError("no terminal can be opened", errno);
        return false;
    }
    resizeTerminal(ours.get(), size);
    master = ours.release();
    slave = theirs.release();
    return true;
}

bool resizeTerminal(int master, TerminalCells size) {
    const winsize cells = cellsOf(size);
    return ::ioctl(master, TIOCSWINSZ, &cells) == 0;
}

void reapOrphans() {
#ifdef __linux__
    siginfo_t info{};
    if (::waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) != 0 || info.si_pid == 0) {
        return;   // nobody has ended
    }
    std::lock_guard<std::mutex> lock(gWaitedMutex);
    for (const pid_t pid : ourChildren()) {
        if (gWaited.count(pid) == 0) {
            ::waitpid(pid, nullptr, WNOHANG);
        }
    }
#endif
}

void endOrphans() {
#ifdef __linux__
    static constexpr int kPasses = 50;
    static constexpr useconds_t kWaitUs = 10000;
    for (int pass = 0; pass < kPasses; ++pass) {
        for (const pid_t pid : ourChildren()) {
            ::kill(pid, SIGKILL);
        }
        pid_t ended = 0;
        while ((ended = ::waitpid(-1, nullptr, WNOHANG)) > 0) {
        }
        if (ended < 0 && errno == ECHILD) {
            return;
        }
        ::usleep(kWaitUs);
    }
#endif
}

Process::~Process() {
    kill();
    wait();
}

bool Process::start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error) {
    if (options.suspended) {
        error = "a suspended start is not supported here";
        return false;
    }
    wait();   // a previous run's worker
    if (options.args.empty()) {
        error = "no program to run";
        return false;
    }
    Environment env = options.env ? *options.env : currentEnvironment();
    const std::string& program = options.args[0];
    const std::string file = program.find('/') != std::string::npos ? program : findOnPath(program, env).string();
    if (file.empty()) {
        error = "cannot start " + program + ": not found";
        return false;
    }
    std::random_device random;
    env[kRunVariable] = std::to_string(::getpid()) + "-" + std::to_string(random()) + "-" + std::to_string(random());
    const std::string run = std::string(kRunVariable) + "=" + env[kRunVariable];
    std::vector<std::string> args = options.args;
    std::vector<std::string> variables;
    for (const auto& [name, value] : env) {
        variables.push_back(name + "=" + value);
    }
    const std::vector<char*> argPointers = pointers(args);
    const std::vector<char*> envPointers = pointers(variables);
    const std::string folder = options.cwd.string();

    File outRead, outWrite, errorRead, errorWrite, inputRead, inputWrite, reportRead, reportWrite;
    const bool terminal = options.terminal.has_value();
    const bool ownErrors = !terminal && (options.errorLines || options.rawErrors);
    if (terminal) {
        int master = -1;
        int slave = -1;
        std::string name;
        if (!openTerminal(*options.terminal, master, slave, name, error)) {
            return false;
        }
        outRead.reset(master);
        outWrite.reset(slave);
        inputWrite.reset(::fcntl(master, F_DUPFD_CLOEXEC, 3));
        inputRead.reset(::fcntl(slave, F_DUPFD_CLOEXEC, 3));
    }
    if ((!terminal && !makePipe(outRead, outWrite)) || (ownErrors && !makePipe(errorRead, errorWrite)) || (options.input && !terminal && !makePipe(inputRead, inputWrite)) ||
        !makePipe(reportRead, reportWrite)) {
        error = lastError("pipe", errno);
        return false;
    }
    if (!options.input && !terminal) {
        inputRead.reset(::open("/dev/null", O_RDONLY | O_CLOEXEC));
    }
    struct sigaction pipeAction {};
    if (::sigaction(SIGPIPE, nullptr, &pipeAction) == 0 && pipeAction.sa_handler == SIG_DFL) {
        ::signal(SIGPIPE, SIG_IGN);   // write() to a child that has gone is an answer, not our end
    }
    std::unique_lock<std::mutex> waited(gWaitedMutex);
    const pid_t pid = ::fork();
    if (pid == 0) {
        becomeProgram(file.c_str(), argPointers.data(), envPointers.data(), folder.empty() ? nullptr : folder.c_str(), options.lowPriority, terminal, inputRead.get(),
                      outWrite.get(), ownErrors ? errorWrite.get() : outWrite.get(), reportWrite.get());
    }
    if (pid < 0) {
        error = lastError("fork", errno);
        return false;
    }
    gWaited.insert(pid);
    waited.unlock();
    if (!terminal && !kOwnSession) {   // a group's first can't begin a session
        ::setpgid(pid, pid);   // the child does it too: whoever comes first
    }
    outWrite.reset();
    errorWrite.reset();
    inputRead.reset();
    reportWrite.reset();
    int failed = 0;
    ssize_t got = 0;
    do {
        got = ::read(reportRead.get(), &failed, sizeof(failed));
    } while (got < 0 && errno == EINTR);
    if (got == static_cast<ssize_t>(sizeof(failed))) {   // nothing: exec closed it
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        forget(pid);
        error = lastError("cannot start " + program, failed);
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pid_ = pid;
        run_ = run;
        readPipe_ = outRead.release();
        errorPipe_ = errorRead.release();
        killed_ = false;
        running_ = true;
    }
    {
        std::lock_guard<std::mutex> lock(inputMutex_);
        inputPipe_ = inputWrite.release();
        if (inputPipe_ >= 0) {
            ::fcntl(inputPipe_, F_SETFL, ::fcntl(inputPipe_, F_GETFL) | O_NONBLOCK);
        }
    }
    options_ = options;
    worker_ = std::thread(&Process::pump, this, std::move(onLine), options.errorLines, std::move(onExit));
    return true;
}

void Process::pump(LineHandler onLine, LineHandler onErrorLine, ExitHandler onExit) {
    const pid_t pid = pid_;
    Stream out{readPipe_, {&onLine, &options_}, options_.rawOutput};
    Stream err{errorPipe_, {&onErrorLine, &options_}, options_.rawErrors};
    err.done = errorPipe_ < 0;
    // As on Windows: what the program leaves running may hold the pipes, and must not keep the run going.
    bool exited = false;
    while (!out.done || !err.done) {
        pollfd files[2] = {{out.done ? -1 : out.pipe, POLLIN, 0}, {err.done ? -1 : err.pipe, POLLIN, 0}};
        const int ready = ::poll(files, 2, exited ? 0 : kPollMs);
        if (ready > 0) {
            if (files[0].revents != 0) {
                out.read();
            }
            if (files[1].revents != 0) {
                err.read();
            }
            continue;
        }
        if (exited) {
            break;   // and drained
        }
        siginfo_t info{};
        exited = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid;
    }
    out.lines.deliver(true);
    err.lines.deliver(true);
    siginfo_t info{};
    while (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOWAIT) != 0 && errno == EINTR) {
    }
    bool killed = false;
    int status = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed = killed_;
        endTree();   // whatever it left behind goes too; it still has its number, so nobody else has
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        forget(pid);
        ::close(readPipe_);
        if (errorPipe_ >= 0) {
            ::close(errorPipe_);
        }
        readPipe_ = errorPipe_ = pid_ = -1;
        running_ = false;
    }
    closeInput();   // after the tree has ended: a write() that waits for it lets go
    if (onExit) {
        onExit(killed ? kKilledExitCode : WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
    }
}

void Process::endTree() const {
    static constexpr int kPasses = 20;   // it may start more while we look
    static constexpr useconds_t kWaitUs = 1000;
    ::kill(-pid_, SIGKILL);
    for (int pass = 0; pass < kPasses; ++pass) {
        const std::vector<pid_t> left = processesOf(run_, pid_);
        if (left.empty()) {
            return;
        }
        for (const pid_t pid : left) {
            ::kill(pid, SIGKILL);
        }
        if (kOwnSession) {
            ::usleep(kWaitUs);   // an ended one is still listed for a moment
        }
    }
}

bool Process::write(const std::string& data) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    std::size_t sent = 0;
    while (inputPipe_ >= 0 && sent < data.size()) {
        const ssize_t wrote = ::write(inputPipe_, data.data() + sent, data.size() - sent);
        if (wrote > 0) {
            sent += static_cast<std::size_t>(wrote);
        } else if (wrote < 0 && errno == EAGAIN) {
            pollfd file{inputPipe_, POLLOUT, 0};
            ::poll(&file, 1, kPollMs);
        } else if (wrote < 0 && errno != EINTR) {
            return false;
        }
    }
    return inputPipe_ >= 0 && sent == data.size();
}

void Process::closeInput() {
    std::lock_guard<std::mutex> lock(inputMutex_);
    if (inputPipe_ >= 0) {
        ::close(inputPipe_);
        inputPipe_ = -1;
    }
}

bool Process::resume() {
    return false;
}

bool Process::resize(TerminalCells size) {
    std::lock_guard<std::mutex> lock(inputMutex_);
    return inputPipe_ >= 0 && resizeTerminal(inputPipe_, size);
}

void Process::kill() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) {
        killed_ = true;
        endTree();
    }
}

void Process::wait() {
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

bool Process::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

unsigned long Process::pid() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_ && pid_ > 0 ? static_cast<unsigned long>(pid_) : 0;
}

bool Process::contains(unsigned long pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ || pid == 0) {
        return false;
    }
    if (::getpgid(static_cast<pid_t>(pid)) == pid_) {
        return true;
    }
    for (const pid_t one : processesOf(run_, pid_)) {
        if (static_cast<unsigned long>(one) == pid) {
            return true;
        }
    }
    return false;
}

std::optional<ProcessUsage> Process::usage() const {
    return std::nullopt;   // later, from /proc
}

int runAndCapture(const ProcessOptions& options, std::vector<std::string>& lines, std::string& error) {
    Process process;
    int exitCode = -1;
    if (!process.start(options, [&lines](const std::string& line) { lines.push_back(line); }, [&exitCode](int code) { exitCode = code; }, error)) {
        return -1;
    }
    process.wait();
    return exitCode;
}

} // namespace build
