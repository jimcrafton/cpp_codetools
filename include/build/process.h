// A child process whose output (stdout and stderr together) arrives line by line on a worker thread. The child and
// everything it starts share one job object: kill() ends the whole tree, and so does destroying the Process. Low
// priority by default, which the tree inherits, so a build does not starve the UI.
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace build {

struct NoCaseLess {
    bool operator()(const std::string& a, const std::string& b) const;
};

// Environment variables by name (case ignored, as Windows does). UTF-8.
using Environment = std::map<std::string, std::string, NoCaseLess>;

Environment currentEnvironment();

// Windows command-line quoting for one argument (CommandLineToArgvW rules), and a whole line.
std::string quoteArgument(const std::string& arg);
std::string commandLine(const std::vector<std::string>& args);

// The first `exe` (with .exe added when it has no extension) in env's PATH; empty when none.
std::filesystem::path findOnPath(const std::string& exe, const Environment& env);

struct ProcessOptions {
    std::vector<std::string> args;   // args[0] is the program (a full path, or found on PATH by CreateProcess)
    std::string rawCommandLine;      // used as is instead of args when set (cmd.exe's own quoting)
    std::filesystem::path cwd;       // empty: this process's
    std::optional<Environment> env;  // empty: this process's
    bool lowPriority = true;
};

class Process;

// Runs to the end and returns the exit code with every line; -1 (and `error`) when it cannot start.
int runAndCapture(const ProcessOptions& options, std::vector<std::string>& lines, std::string& error);

class Process {
public:
    using LineHandler = std::function<void(const std::string& line)>;   // UTF-8, no line end; worker thread
    using ExitHandler = std::function<void(int exitCode)>;              // after the last line; worker thread

    Process() = default;
    ~Process();   // kills the tree and waits for the worker
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // False, with `error`, when the program cannot be started (no handler is called then).
    bool start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error);
    // Ends the child and everything it started; the exit handler still runs (with exit code kKilledExitCode).
    void kill();
    // Blocks until the worker has delivered the exit.
    void wait();
    bool running() const;

    static constexpr int kKilledExitCode = -1073741510;   // STATUS_CONTROL_C_EXIT, what a killed build reports

private:
    void pump(LineHandler onLine, ExitHandler onExit);

    mutable std::mutex mutex_;
    void* job_ = nullptr;
    void* process_ = nullptr;
    void* readPipe_ = nullptr;
    bool killed_ = false;
    bool running_ = false;
    std::thread worker_;
};

} // namespace build
