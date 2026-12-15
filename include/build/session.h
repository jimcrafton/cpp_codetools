// The IDE's build: the folder's presets, the one selected, and configure/build/rebuild/clean runs of it on a worker
// thread, with their output and problems. Thread-safe: the UI polls it (version()) and the MCP tools drive it.
#pragma once

#include "build/devenv.h"
#include "build/diagnostics.h"
#include "build/presets.h"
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
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace build {

enum class Action { Configure, Build, Rebuild, Clean };

const char* actionName(Action action);

// A target CMake's File API reports for the selected preset's build folder.
struct TargetInfo {
    std::string name;
    std::string type;       // executable, static library, ... (cmakemodel::toString)
    std::string kind;       // application, library, test, tool, input
    std::string artifact;   // the built file, absolute; empty for none

    bool operator==(const TargetInfo& o) const { return name == o.name && type == o.type && kind == o.kind && artifact == o.artifact; }
};

struct Status {
    bool running = false;
    Action action = Action::Build;   // the running one, else the last one
    std::string choice;              // the preset it ran on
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

    // Reads the folder's presets (again). The selection stays when the folder still offers it, else the first choice.
    void setFolder(const std::filesystem::path& folder);
    std::filesystem::path folder() const;
    Presets presets() const;
    std::vector<BuildChoice> choices() const;
    std::string selected() const;
    bool select(const std::string& id);
    // The selected choice's build folder ("" when none).
    std::filesystem::path binaryDir() const;

    // The selected preset's targets, from its last configure (empty before one); applications first, then by name.
    std::vector<TargetInfo> targets() const;
    // The target builds use when start() is given none ("" = all). Kept by name across presets and configures;
    // select fails for a name the current targets do not have (unless there are none yet).
    std::string selectedTarget() const;
    // The File API model the targets came from (null before a configure); replaced, never changed, by later reads.
    std::shared_ptr<const cmakemodel::Model> model() const;
    bool selectTarget(const std::string& name);
    // Reads the File API reply again (after a configure that ran outside the IDE, say). In the background: targets()
    // and version() change when it is done.
    void refreshTargets();

    // Starts an action on the selected preset. False, with `error`, while another runs or with nothing to build.
    // target "" builds the selected target; "all" builds everything.
    bool start(Action action, const std::string& target, std::string& error);
    void cancel();
    // True when idle within the timeout.
    bool waitIdle(std::chrono::milliseconds timeout);

    Status status() const;
    // Changes whenever anything above changes (output, problems, state, presets, selection).
    std::uint64_t version() const { return version_.load(); }
    // Output lines from absolute index `from` on; `next` is where the next call starts. Lines dropped past
    // kMaxOutputLines are skipped.
    std::vector<std::string> output(std::size_t from, std::size_t& next) const;
    std::vector<Diagnostic> diagnostics() const;

    // The cmake.exe the runs use, once known (after the first run started).
    std::filesystem::path cmakeExe() const;

private:
    void run(Action action, BuildChoice choice, std::string target);
    // One child process to its end; false when it failed or was cancelled.
    bool step(const std::vector<std::string>& args, const std::filesystem::path& buildDir, int& exitCode);
    bool prepareEnvironment(const ConfigurePreset& preset);
    // Reads the targets for `choice` (no lock held; takes it to store them).
    void loadTargets(const BuildChoice& choice);
    // The same on the loader thread (a big project's reply takes a few hundred ms to read).
    void loadTargetsLater(const BuildChoice& choice);
    void loaderMain();
    void readFolder(const std::filesystem::path& folder);
    void line(const std::string& text);
    // An error of the IDE's own (no tool to run): to the output and the problems.
    void fail(const std::string& message);
    void bump() { ++version_; }

    const std::filesystem::path devEnvCache_;
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    std::atomic<std::uint64_t> version_{1};
    std::filesystem::path folder_;
    Presets presets_;
    std::string selected_;
    Status status_;
    std::deque<std::string> output_;
    std::size_t firstLine_ = 0;   // absolute index of output_.front()
    std::vector<Diagnostic> diagnostics_;
    std::vector<TargetInfo> targets_;
    std::shared_ptr<const cmakemodel::Model> model_;
    std::uint64_t targetReads_ = 0;    // reads started; a read stores its result only if none started later has stored
    std::uint64_t targetsFrom_ = 0;    // the read targets_ came from
    std::string selectedTarget_;
    std::optional<DevEnvironment> devEnv_;
    std::optional<Environment> env_;
    std::filesystem::path cmake_;
    bool cancelRequested_ = false;
    std::thread worker_;
    std::condition_variable loaderWake_;
    std::optional<BuildChoice> loaderWanted_;
    bool loaderStop_ = false;
    std::thread loader_;
    Process process_;   // last: destroyed first
};

} // namespace build
