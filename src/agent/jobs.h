// The agent's jobs, one per channel: a program that runs, or the question what the host has. Each ends with "end".
#pragma once

#include "ask.h"

#include <build/process.h>
#include <remote/link.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace agent {

class Job {
public:
    Job(remote::Link& link, std::uint32_t channel) : link_(link), channel_(channel) {}
    virtual ~Job() = default;

    // On the reader's thread: must not block. True: done with the data.
    virtual bool message(remote::Message& message) = 0;
    // Ends what it runs. The job ends soon after.
    virtual void kill() = 0;
    bool ended() const { return ended_; }

protected:
    // The last message; `fields`: a JSON object.
    void end(const std::string& fields);

    remote::Link& link_;
    const std::uint32_t channel_;

private:
    std::atomic<bool> ended_{false};
};

// "process" {args:[...], cwd, env:{...}, input:true}: "data" {stream:"out"|"err"}, then "end" {code} or {error}. In: "data" and "eof" for its input, "kill".
// unset:[...]: variables it doesn't get. ask:true: what it and ssh ask comes as "ask" {id} with the question as its data, and "answer" {id, text} goes back; no
// text: the user doesn't say.
// With terminal:{columns,rows} it runs in a terminal: "started" {pid} first, all output is "out", and "typed" {hex} and "resize" {columns,rows} come in.
class ProcessJob : public Job {
public:
    static constexpr std::size_t kMaxArguments = 4096;

    static constexpr std::size_t kMaxTyped = 1u << 20;   // waiting for a program that doesn't read; more is dropped

    // program: this one's full path, for what asks.
    ProcessJob(remote::Link& link, const remote::Message& request, const build::Environment& env, const std::string& program);
    ~ProcessJob() override;

    bool message(remote::Message& message) override;
    void kill() override;

private:
    void run();   // the worker: starts it, then feeds its input

    build::ProcessOptions options_;
    std::string problem_;   // of the request
    build::Process process_;
    std::unique_ptr<Questions> questions_;   // about process_
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<std::string> input_;
    std::deque<std::string> typed_;
    std::size_t typedBytes_ = 0;
    bool inputEnds_ = false;
    bool killed_ = false;
    std::thread worker_;
};

// "terminal" {columns, rows}: a terminal for a program that somebody else starts (gdb). "started" {name}, "data" and at last "end" {}. In: "typed" and
// "resize" as above; "done": its program has ended, so what is left is sent and that was it; "kill": it ends the program that has the terminal too.
class TerminalJob : public Job {
public:
    TerminalJob(remote::Link& link, const remote::Message& request);
    ~TerminalJob() override;

    bool message(remote::Message& message) override;
    void kill() override;

private:
    static constexpr int kPollMs = 15;
    static constexpr int kQuietMs = 50;   // nothing for so long after "done": nothing more comes

    void run();

    build::TerminalCells size_;
    std::mutex mutex_;   // the four below
    std::string typed_;
    bool resized_ = false;
    bool done_ = false;
    bool killed_ = false;
    std::thread worker_;
};

// "tools": "tool" {name, path, version} for each compiler, build tool and debugger there is, then "end".
class ToolsJob : public Job {
public:
    static constexpr int kSeconds = 5;   // each tool's time to say its version

    ToolsJob(remote::Link& link, const remote::Message& request, const build::Environment& env);
    ~ToolsJob() override;

    bool message(remote::Message& message) override;
    void kill() override;

private:
    void run();

    const build::Environment env_;
    std::atomic<bool> killed_{false};
    std::thread worker_;
};

// Runs it, for at most `seconds`. False: it didn't start or was ended.
// On the PATH; a debugger also where Xcode keeps it, which is on no PATH. Empty: not there.
std::filesystem::path findTool(const std::string& name, const build::Environment& env, const std::atomic<bool>* killed = nullptr);
bool runFor(const build::ProcessOptions& options, int seconds, std::vector<std::string>& lines, const std::atomic<bool>* killed = nullptr);

// Our environment with the PATH of the user's login shell: ssh's own lacks what their profile adds.
build::Environment loginEnvironment();
// "path" {folders:[...]}, before the first job: the user's own folders, which go before that PATH. Only full paths.
void putFirst(build::Environment& env, const std::vector<std::string>& folders);

} // namespace agent
