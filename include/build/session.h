// The IDE's build: the folder's backend (build/backend.h), its choice and target selected, and configure/build/rebuild/
// clean runs on a worker thread, with their output and problems. Thread-safe: the UI polls it (version()) and the MCP
// tools drive it.
#pragma once

#include "build/backend.h"
#include "build/devenv.h"
#include "build/diagnostics.h"
#include "build/process.h"

#include <cmakemodel/model.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace build {

class CMakeBackend;

struct Status {
    bool running = false;
    Action action = Action::Build;   // the running one, else the last one
    std::string choice;              // the choice it ran on
    std::string host;                // where: Backend::host()
    std::string target;              // "" = all
    bool hasRun = false;             // an action has finished since the folder was opened
    bool succeeded = false;          // of the last finished action
    bool cancelled = false;
    int exitCode = 0;
    double seconds = 0;              // how long the last finished action took
    std::size_t errors = 0;
    std::size_t warnings = 0;
    std::string summary;             // one line: "Build succeeded (3.1 s)", "Build failed: 2 errors", ...
    std::size_t firstLine = 0;       // output index where the running (or last) action's output starts
};

class BuildSession {
public:
    static constexpr std::size_t kMaxOutputLines = 50000;

    // devEnvCache: where the captured VS environment is kept between runs (empty: not kept).
    explicit BuildSession(std::filesystem::path devEnvCache = {});
    ~BuildSession();   // cancels a run and waits for it
    BuildSession(const BuildSession&) = delete;
    BuildSession& operator=(const BuildSession&) = delete;

    // Finds the folder's backend (detectBackend), or reads its project files again when it is the same folder and kind.
    // The selection stays when the folder still offers it, else the first choice.
    void setFolder(const std::filesystem::path& folder);
    // The same with a given backend (null: nothing to build).
    // A backend that builds on a host stays until another is given: setFolder(folder) for the same folder only reads its files again.
    void setFolder(const std::filesystem::path& folder, std::shared_ptr<Backend> backend);
    std::filesystem::path folder() const;
    // No backend, and .bob files with no bob.json5 (as of the last setFolder): "Create bob.json5" is offered.
    bool bobSourcesWithoutProject() const;
    std::shared_ptr<Backend> backend() const;
    // The backend when it is CMake's (presets, the File API model, cmake.exe), else null.
    std::shared_ptr<CMakeBackend> cmakeBackend() const;
    std::vector<Choice> choices() const;
    std::string selected() const;
    // The Visual Studio environment its builds run in, for a shell that wants the same.
    std::shared_ptr<DevEnvironmentSource> devEnvironment() const { return devEnv_; }
    bool select(const std::string& id);
    // The selected choice's build folder ("" when none).
    std::filesystem::path binaryDir() const;

    // The selected choice's targets (empty before they are known); applications first, then by name.
    std::vector<TargetInfo> targets() const;
    // The target builds use when start() is given none ("" = all). Kept by name across choices and configures;
    // select fails for a name the current targets do not have (unless there are none yet).
    std::string selectedTarget() const;
    bool selectTarget(const std::string& name);
    // The file a target of the selected choice builds ("" when unknown).
    std::filesystem::path outputOf(const std::string& target) const;
    // cmakeBackend()'s File API model; null for other kinds and before a configure.
    std::shared_ptr<const cmakemodel::Model> model() const;
    // Reads the targets again (after a configure that ran outside the IDE, say). In the background: targets() and
    // version() change when it is done.
    void refreshTargets();

    // Starts an action on the selected choice. False, with `error`, while another runs or with nothing to build.
    // target "" builds the selected target; "all" builds everything.
    bool start(Action action, const std::string& target, std::string& error);
    void cancel();
    // True when idle within the timeout.
    bool waitIdle(std::chrono::milliseconds timeout);

    Status status() const;
    // Changes whenever anything above changes (output, problems, state, choices, targets, selection).
    std::uint64_t version() const;
    // Output lines from absolute index `from` on; `next` is where the next call starts. Lines dropped past
    // kMaxOutputLines are skipped.
    std::vector<std::string> output(std::size_t from, std::size_t& next) const;
    std::vector<Diagnostic> diagnostics() const;

private:
    void run(Action action, std::shared_ptr<Backend> backend, Choice choice, std::string target);
    // One child process to its end, its output read by `parser`; false when it failed or was cancelled.
    bool step(const Backend& backend, const std::vector<std::string>& args, OutputParser& parser, const Environment& env, int& exitCode);
    void line(const std::string& text);
    // An error or warning of the IDE's own (no tool to run): to the output and the problems.
    void report(Severity severity, const std::string& message);
    void fail(const std::string& message) { report(Severity::Error, message); }
    void bump() { ++version_; }

    const std::shared_ptr<DevEnvironmentSource> devEnv_;
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    std::atomic<std::uint64_t> version_{1};   // plus the backend's
    std::filesystem::path folder_;
    std::shared_ptr<Backend> backend_;
    bool bobWithoutProject_ = false;
    std::string selected_;
    Status status_;
    std::deque<std::string> output_;
    std::size_t firstLine_ = 0;   // absolute index of output_.front()
    std::vector<Diagnostic> diagnostics_;
    std::string selectedTarget_;
    bool cancelRequested_ = false;
    std::thread worker_;
    std::shared_ptr<Runner> runner_;    // of the running step
    std::shared_ptr<Backend> running_;  // of the run
};

} // namespace build
