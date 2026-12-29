// Runs the user's git.exe for one folder (docs/feature-roadmap.md, 35). Two kinds of call: query(), what the IDE does on its
// own, which never runs a program the repository's config names and never leaves this computer; and act(), what the user
// started, with their normal config. docs/ide-mcp-security.md, "Opening a folder you don't trust". Any thread.
#pragma once

#include <build/process.h>

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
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
    std::filesystem::path root;        // the work tree's top
    std::filesystem::path gitDir;      // .git, or where a .git file (a worktree, a submodule) says it is
    std::filesystem::path commonDir;   // what worktrees share: refs, config; gitDir when it isn't one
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

struct ActOptions {
    std::string input;                                          // for its stdin
    std::vector<std::pair<std::string, std::string>> env;       // on top of the user's
    std::function<void(build::Process&)> started;               // it runs until ended
    std::function<void()> ended;
};

class Client {
public:
    static constexpr std::size_t kMaxOutput = 256u << 20;   // more is cut off and the call fails

    // `emptyFolder`: one of ours with nothing in it, made when missing: where hooks are looked for, and git's config reader runs.
    Client(std::filesystem::path git, Repository repository, std::filesystem::path emptyFolder);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    const Repository& repository() const { return repository_; }
    const std::filesystem::path& program() const { return git_; }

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

    std::filesystem::path git_;
    Repository repository_;
    std::filesystem::path empty_;
    std::atomic<bool> trusted_{false};

    std::mutex configMutex_;
    bool configRead_ = false;
    ConfigReport config_;
    std::vector<Stamp> stamps_;

    std::mutex runningMutex_;
    std::set<build::Process*> running_;
    bool stopped_ = false;
};

}  // namespace git
