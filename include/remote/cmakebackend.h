// Builds the open CMake project on a host (docs/remote-host-plan.md, RH-3): each run first sends what changed, then cmake runs there, in the host's own
// environment, and its problems and targets come back with this computer's file names. A folder opened on the host (RH-6d) is built where it is:
// nothing is pushed, and the saves that wait go first.
#pragma once

#include "remote/process.h"
#include "remote/push.h"

#include <build/backend.h>
#include <build/presets.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace remote {

struct HostOutput {
    int code = -1;
    std::string out;       // bytes
    std::string err;       // its last lines
    std::string problem;   // why there is no exit code
    bool ok() const { return problem.empty() && code == 0; }
};
// Runs a program there to its end. More than maxBytes of output fails. Blocking; cancel ends it.
HostOutput runOnHost(const std::shared_ptr<Agent>& agent, const std::vector<std::string>& args, const std::string& cwd, const std::atomic<bool>& cancel, std::size_t maxBytes);

// Reads gcc's, clang's, ld's and CMake's problems, with the host's file names turned into this computer's.
class HostOutputParser : public build::OutputParser {
public:
    // map: the project. buildDir: there, where the compiler's relative names start. outside: the folder here that has copies of the host's own
    // files (its headers); fetch is asked at the end for those a problem is in.
    HostOutputParser(PathMap map, std::string buildDir, std::filesystem::path outside, std::function<void(const std::vector<std::string>& files)> fetch);

    std::vector<build::Diagnostic> feed(const std::string& line) override;
    std::vector<build::Diagnostic> finish() override;
    std::optional<std::string> shown(const std::string& line) const override;   // the project's files as they are named here

    // Where the copy of a host's file is; empty: its name can't be one here.
    static std::filesystem::path copyOf(const std::filesystem::path& outside, const std::string& file);

private:
    PathMap map_;
    std::string buildDir_;
    std::filesystem::path outside_;
    std::function<void(const std::vector<std::string>&)> fetch_;
    build::DiagnosticParser parser_;
    std::vector<std::string> wanted_;
};

class RemoteCMakeBackend : public build::Backend {
public:
    static constexpr const char* kKind = "cmake-host";
    static constexpr std::size_t kMaxReply = 256u << 20;
    static constexpr std::size_t kMaxFetched = 4u << 20;   // of a host's own file a problem is in
    static constexpr std::size_t kMaxFetchedFiles = 30;

    struct Options {
        std::filesystem::path folder;
        std::string host;                      // the user's name for it
        HostInfo info;
        std::shared_ptr<Agent> agent;
        std::shared_ptr<git::Client> git;      // the folder's repository; may be null
        std::string work;                      // the project's work folder there (remote/work.h)
        std::filesystem::path builtinHeaders;  // clang's own, for the editors (remote/headers.h)
        std::string inPlace;                   // the folder there that `folder` is the copy of; empty: it is pushed to `work`
        std::function<bool(const std::atomic<bool>& cancel, std::string& error)> settled;   // inPlace: waits until the host has every save
    };

    explicit RemoteCMakeBackend(Options options);
    ~RemoteCMakeBackend() override;
    RemoteCMakeBackend(const RemoteCMakeBackend&) = delete;
    RemoteCMakeBackend& operator=(const RemoteCMakeBackend&) = delete;

    // What the host sent back is kept here: .codetools/remote/<host>, below it a folder per choice.
    static std::filesystem::path cacheOf(const std::filesystem::path& folder, const std::string& host);

    std::string kind() const override { return kKind; }
    std::filesystem::path folder() const override { return options_.folder; }
    std::string host() const override { return options_.host; }
    std::unique_ptr<build::Runner> runner() const override;
    void cancel() override { cancel_ = true; }
    void reload() override;
    std::vector<build::Choice> choices() const override;
    std::string problem() const override;
    // Here: what came back of that choice. The build itself is in buildFolder().
    std::filesystem::path buildDir(const std::string& choice) const override;
    // There.
    std::string buildFolder(const std::string& choice) const;
    void watch(const std::string& choice) override;
    void refreshTargets() override;
    void readTargetsNow(const std::string& choice) override;
    std::vector<build::TargetInfo> targets() const override;
    std::filesystem::path outputOf(const std::string&, const std::string&) const override { return {}; }   // nothing of it is here
    build::HostEditing editing() const override;
    std::uint64_t version() const override { return version_.load(); }
    bool prepare(const std::string& choice, build::Environment& env, const std::function<void(const std::string&)>& say, std::string& error) override;
    bool needsConfigure(const std::string& choice) const override;
    std::vector<std::string> configureCommand(const std::string& choice) override;
    bool buildSteps(const std::string& choice, build::Action action, const std::string& target, std::vector<build::BuildStep>& steps, std::string& error) override;
    std::unique_ptr<build::OutputParser> parser(const std::string& choice) const override;

private:
    build::ConfigurePreset configureOf(const std::string& choice) const;
    // In the project's folder really: .codetools, or a folder in it, may be a link that leads elsewhere.
    bool isInside(const std::filesystem::path& folder) const;
    void fetchReply(const std::string& choice);
    // Where codetools builds: inside the work folder, or inside the opened folder but never in its .git or .codetools.
    bool mayBuildIn(const std::string& folder) const;
    // No link leads out of the opened folder.
    bool staysInPlace(const std::string& folder, std::string& error) const;
    bool push(const std::function<void(const std::string&)>& say, std::string& error);
    void readCache(const std::string& choice);
    // On a thread of its own, after a run and for another choice: the headers and compile commands for the editors.
    void prepareEditing(const std::string& choice);
    void editorMain();
    static void fetchFiles(const std::shared_ptr<Agent>& agent, const std::string& cwd, const std::filesystem::path& outside, const std::vector<std::string>& files);

    const Options options_;
    const std::string root_;         // there: builds stay in it
    const std::string source_;       // the project there
    const PathMap map_;
    const std::filesystem::path cache_;
    SumCache sums_;
    std::atomic<bool> cancel_{false};
    std::atomic<std::uint64_t> version_{1};
    mutable std::mutex mutex_;
    build::Presets presets_;
    std::string watched_;
    std::vector<build::TargetInfo> targets_;
    bool ninja_ = true;    // the host has it
    std::size_t cores_ = 1;
    std::mutex cacheMutex_;   // the files in cache_
    std::thread loader_;      // refreshTargets(); from one thread only
    build::HostEditing editing_;            // these with mutex_
    std::string editorWanted_;
    std::condition_variable editorWake_;
    std::atomic<bool> ending_{false};
    std::thread editorWorker_;
};

} // namespace remote
