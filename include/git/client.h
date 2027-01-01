// Runs the user's git.exe for one folder (docs/feature-roadmap.md, 35). Two kinds of call: query(), what the IDE does on its
// own, which never runs a program the repository's config names and never leaves this computer; and act(), what the user
// started, with their normal config. docs/ide-mcp-security.md, "Opening a folder you don't trust". Any thread.
// For the copy of a folder on a host (docs/remote-host-plan.md, RH-6e) a Runner runs the host's git there instead.
#pragma once

#include <build/process.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace git {

// The first git.exe on PATH, looking only in absolute folders on this computer that aren't in `folder`. Empty: none.
std::filesystem::path findGit(const build::Environment& env, const std::filesystem::path& folder);

struct Output {
    bool started = false;
    int exitCode = -1;
    std::string out;   // bytes
    std::string err;   // git's messages, or why it didn't start
    bool ok() const { return started && exitCode == 0; }
};

struct Repository {
    // The same on a host: full paths there.
    struct There {
        std::string root;        // empty: the repository is on this computer
        std::string gitDir;
        std::string commonDir;
    };

    std::filesystem::path root;        // the work tree's top; of one on a host, the copy's here
    std::filesystem::path gitDir;      // .git, or where a .git file (a worktree, a submodule) says it is
    std::filesystem::path commonDir;   // what worktrees share: refs, config; gitDir when it isn't one
    There there;                       // then the two above are empty
};

// The repository `folder` is in. Neither: not in one, or `problem` says why git isn't run for it.
struct Found {
    bool found = false;
    Repository repository;
    std::string problem;
};
Found findRepository(const std::filesystem::path& folder);

// What the repository's own config files say that decides how git may be run.
struct ConfigReport {
    std::string problem;                // it leads off this computer: git isn't run at all
    std::vector<std::string> filters;   // filter.<name>s that name a program
};

// A program that runs on a host.
class RunningThere {
public:
    virtual ~RunningThere() = default;
    virtual void kill() = 0;   // any thread; nothing when it has ended
};

struct ActOptions {
    std::string input;                                          // for its stdin
    std::vector<std::pair<std::string, std::string>> env;       // on top of the user's
    std::function<void(build::Process&)> started;               // it runs until ended
    std::function<void()> ended;
    // On a host: what runs there, and a question of git or ssh there (nullopt: the user doesn't say).
    std::function<void(std::shared_ptr<RunningThere>)> startedThere;
    std::function<std::optional<std::string>(const std::string& prompt)> ask;
};

// Runs programs on a host, for a repository there (remote::HostGit). Any thread.
class Runner {
public:
    struct Call {
        std::vector<std::string> args;                          // the program first
        std::string cwd;
        std::vector<std::pair<std::string, std::string>> env;   // on top of the host's
        std::vector<std::string> unset;                         // not from the host's
        std::string input;
        std::size_t maxOutput = 0;
        std::function<void(std::shared_ptr<RunningThere>)> started;
        std::function<std::optional<std::string>(const std::string& prompt)> ask;   // empty: nothing may ask
    };

    virtual ~Runner() = default;
    virtual Output run(const Call& call) = 0;   // blocks
    virtual void stop() = 0;                    // ends every call, and refuses new ones
};

// The repository whose top is `folder`, a full path on the host; its copy here is `copy`. version: what git there says of itself.
Found findRepository(Runner& runner, const std::string& folder, const std::filesystem::path& copy, std::string& version);

class Client {
public:
    static constexpr std::size_t kMaxOutput = 256u << 20;   // more is cut off and the call fails

    // `emptyFolder`: one of ours with nothing in it, made when missing: where hooks are looked for, and git's config reader runs.
    Client(std::filesystem::path git, Repository repository, std::filesystem::path emptyFolder);
    // repository: from findRepository() with the same runner.
    Client(std::shared_ptr<Runner> runner, Repository repository);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    const Repository& repository() const { return repository_; }
    const std::filesystem::path& program() const { return git_; }   // empty on a host
    bool isThere() const { return runner_ != nullptr; }              // on a host

    // The user trusts this folder's git settings: its filters run in query() too.
    void setTrusted(bool trusted) { trusted_ = trusted; }
    bool trusted() const { return trusted_; }

    // Read again when one of the files it came from changed.
    ConfigReport config();
    // True when query() leaves out filters the repository names.
    bool filtersOff();

    Output query(const std::vector<std::string>& args);
    Output act(const std::vector<std::string>& args, const ActOptions& options = {});

    // The blob `spec` (HEAD:path, :path, an id) names, as the work tree would have it: line ends (core.autocrlf) and filters
    // applied, or as it is stored when filtersOff(). `raw`: as it is stored.
    Output blob(const std::string& spec, bool raw = false);

    // Files in .git, by their names in it: MERGE_HEAD, rebase-merge/onto. nullopt: there is none, or it is far too large for one.
    std::vector<std::optional<std::string>> stateFiles(const std::vector<std::string>& names);

    // Ends every call that runs, and refuses new ones.
    void stop();

    // For tests: the arguments query() puts before a command's own, and the variables it sets.
    std::vector<std::string> queryArguments(const std::vector<std::string>& filters) const;
    static void setQueryEnvironment(build::Environment& env);

private:
    struct Stamp {
        std::filesystem::path file;
        std::uintmax_t size = 0;
        std::filesystem::file_time_type time;
        bool exists = false;
        bool operator==(const Stamp& other) const {
            return file == other.file && size == other.size && time == other.time && exists == other.exists;
        }
    };
    static Stamp stampOf(const std::filesystem::path& file);
    Output run(const std::vector<std::string>& args, const std::filesystem::path& cwd, const build::Environment& env, const ActOptions& options);
    ConfigReport readConfig(std::vector<Stamp>& stamps);
    Output runThere(std::vector<std::string> args, bool query, const ActOptions& options);
    ConfigReport readConfigThere();

    static constexpr std::chrono::seconds kConfigAge{1};   // on a host, where its files aren't looked at: read again after that

    const std::shared_ptr<Runner> runner_;   // null: here
    std::filesystem::path git_;
    Repository repository_;
    std::filesystem::path empty_;
    std::atomic<bool> trusted_{false};

    std::mutex configMutex_;
    bool configRead_ = false;
    ConfigReport config_;
    std::vector<Stamp> stamps_;
    std::chrono::steady_clock::time_point configTime_;

    std::mutex runningMutex_;
    std::set<build::Process*> running_;
    bool stopped_ = false;
};

}  // namespace git
