// A child process whose output (stdout and stderr together, or apart) arrives line by line on a worker thread; its
// stdin is NUL or a pipe the owner writes to. The child and
// everything it starts share one job object: kill() ends the whole tree, and so does destroying the Process. Low
// priority by default, which the tree inherits, so a build does not starve the UI.
// Linux and macOS (process_posix.cpp): the tree is a process group. On Linux everything started also carries a variable of the run, by which
// kill() finds what left the group. A program that a signal ends has the exit code 128 + signal, as in a shell.
#pragma once

#include <chrono>
#include <cstdint>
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

// Environment variables by name (on Windows case is ignored, as it does). UTF-8.
using Environment = std::map<std::string, std::string, NoCaseLess>;

Environment currentEnvironment();

// Windows command-line quoting for one argument (CommandLineToArgvW rules), and a whole line.
std::string quoteArgument(const std::string& arg);
std::string commandLine(const std::vector<std::string>& args);

// The first `exe` (with .exe added when it has no extension) in env's PATH; empty when none.
std::filesystem::path findOnPath(const std::string& exe, const Environment& env);

using LineHandler = std::function<void(const std::string& line)>;   // UTF-8, no line end; worker thread

#ifndef _WIN32
struct TerminalCells {
    std::size_t columns = 80;
    std::size_t rows = 24;
};
// A pseudo-terminal: what is written to `slave` is read from `master`, and the other way round. Neither is inherited.
bool openTerminal(TerminalCells size, int& master, int& slave, std::string& name, std::string& error);
bool resizeTerminal(int master, TerminalCells size);
#endif

struct ProcessOptions {
    std::vector<std::string> args;   // args[0] is the program (a full path, or found on PATH by CreateProcess)
    std::string rawCommandLine;      // used as is instead of args when set (cmd.exe's own quoting)
    std::filesystem::path cwd;       // empty: this process's
    std::optional<Environment> env;  // empty: this process's
    bool lowPriority = true;
    bool fullSpeed = false;          // Windows doesn't slow it down while it has no window in front (Windows only)
    bool suspended = false;          // it runs nothing before Process::resume() (Windows only: elsewhere the start fails)
    bool endsItself = false;         // it isn't ended when this process is gone: it notices that its input ended (Windows only)
    bool input = false;              // stdin is a pipe fed by Process::write (else NUL)
    std::function<void(const char* data, std::size_t size)> rawOutput;   // set: stdout's bytes as they come, instead of lines
    std::function<void(const char* data, std::size_t size)> rawErrors;   // the same for stderr, which then has its own pipe
    LineHandler errorLines;          // set: stderr gets its own pipe and lines (else it joins stdout)
    std::size_t maxLineBytes = 0;    // > 0: a longer line is dropped, not buffered, and reported to oversizeLine
    std::function<void(std::size_t bytes)> oversizeLine;   // worker thread
#ifndef _WIN32
    std::optional<TerminalCells> terminal;   // set: it runs in a terminal of its own, which is its input and all its output (rawOutput)
#endif
};

// What a Process and everything it started use at one moment (Process::usage).
struct ProcessUsage {
    struct Entry {
        unsigned long pid = 0;
        std::uint64_t creationTime = 0;   // FILETIME ticks; with the pid it names one process, as a pid can be reused
        std::string name;                 // the program's file name, UTF-8
        std::chrono::nanoseconds cpuTime{0};   // user and kernel
        std::uint64_t privateBytes = 0;
        std::uint64_t workingSet = 0;
    };
    std::chrono::nanoseconds cpuTime{0};   // since the start, with the processes that have ended: more than the entries' sum
    std::uint64_t privateBytes = 0;        // the entries' sum
    std::uint64_t workingSet = 0;          // the entries' sum
    std::vector<Entry> processes;          // the running ones that could be read
};

class Process;

// Runs to the end and returns the exit code with every line; -1 (and `error`) when it cannot start.
int runAndCapture(const ProcessOptions& options, std::vector<std::string>& lines, std::string& error);

#ifndef _WIN32
// For a program that adopts what its children leave (PR_SET_CHILD_SUBREAPER; Linux only, elsewhere nothing happens). What got away from its run
// becomes our child: the first gives back the ended ones, the second ends them all, and every Process's program too.
void reapOrphans();
void endOrphans();
#endif

class Process {
public:
    using LineHandler = build::LineHandler;
    using ExitHandler = std::function<void(int exitCode)>;              // after the last line; worker thread

    Process() = default;
    ~Process();   // kills the tree and waits for the worker
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // False, with `error`, when the program cannot be started (no handler is called then).
    bool start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error);
    // Lets a child that was started suspended run. False when none waits for it.
    bool resume();
    // Ends the child and everything it started; the exit handler still runs (with exit code kKilledExitCode).
    void kill();
    // Blocks until the worker has delivered the exit.
    void wait();
    bool running() const;
    // The child's; 0 when it isn't running.
    unsigned long pid() const;
    // Process `pid` is the child or something it started (its job), while running.
    bool contains(unsigned long pid) const;
    // CPU time and memory of the child and everything it started; nullopt when nothing runs. Any thread; kill() doesn't wait for it.
    std::optional<ProcessUsage> usage() const;
    // With ProcessOptions::input: sends bytes to the child's stdin. Blocks while the pipe is full (kill() breaks
    // that); false once the child or the input is gone.
    bool write(const std::string& data);
    // Ends the child's stdin (EOF).
    void closeInput();
#ifndef _WIN32
    // With ProcessOptions::terminal. False: it has ended.
    bool resize(TerminalCells size);
#endif

    static constexpr int kKilledExitCode = -1073741510;   // STATUS_CONTROL_C_EXIT, what a killed build reports

private:
    static constexpr unsigned long kInputPipeBytes = 1u << 20;   // stdin pipe buffer: a large prompt fits

    void pump(LineHandler onLine, LineHandler onErrorLine, ExitHandler onExit);

    ProcessOptions options_;   // this run's; the worker reads the line limits from it
    mutable std::mutex mutex_;
#ifdef _WIN32
    void* job_ = nullptr;
    void* process_ = nullptr;
    void* thread_ = nullptr;   // the child's first, while it is suspended
    void* readPipe_ = nullptr;
    void* errorPipe_ = nullptr;
#else
    void endTree() const;   // mutex_ is held

    int pid_ = -1;          // the group's too
    int readPipe_ = -1;
    int errorPipe_ = -1;
    std::string run_;       // "CODETOOLS_RUN=..." of this run
#endif
    std::mutex inputMutex_;   // its own lock: a blocked write must not stop kill()
#ifdef _WIN32
    void* inputPipe_ = nullptr;
#else
    int inputPipe_ = -1;
#endif
    bool killed_ = false;
    bool running_ = false;
    std::thread worker_;
};

// Runs the commands of a build: here (Process), or on a host (remote/cmakebackend.h). One at a time.
class Runner {
public:
    // problem: why there is no exit code (the connection to the host was lost); empty: there is one.
    using ExitHandler = std::function<void(int exitCode, const std::string& problem)>;

    virtual ~Runner() = default;
    // As Process's.
    virtual bool start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error) = 0;
    virtual void kill() = 0;
    virtual void wait() = 0;
};

class LocalRunner : public Runner {
public:
    bool start(const ProcessOptions& options, LineHandler onLine, ExitHandler onExit, std::string& error) override {
        return process_.start(options, std::move(onLine), [onExit = std::move(onExit)](int code) { onExit(code, {}); }, error);
    }
    void kill() override { process_.kill(); }
    void wait() override { process_.wait(); }

private:
    Process process_;
};

} // namespace build
