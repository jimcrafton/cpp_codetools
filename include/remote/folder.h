// A folder on the host that the user opened as their project (docs/remote-host-plan.md, RH-6): listing, reading and changing its files through the
// agent. Blocking: on a worker thread. What the host says is checked, but its names are its own: see Listed.
// Only for a folder the user picked and said yes to. Never on behalf of Claude, an MCP client, a script or a project.
#pragma once

#include "remote/agent.h"
#include "remote/work.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace remote {

// The folders in a folder of the host.
struct Browsed {
    std::string error;
    std::string path;                 // really, without links
    std::string refusal;              // why this one can't be opened as a project; empty: it can
    std::vector<std::string> folders;
    bool more = false;                // there are too many to show them all
};
// path: empty for the home folder.
Browsed browse(Agent& agent, const std::string& path);

class HostFolder {
public:
    // The agent outlives it.
    explicit HostFolder(Agent& agent);
    ~HostFolder();
    HostFolder(const HostFolder&) = delete;
    HostFolder& operator=(const HostFolder&) = delete;

    // real: with an error, where the path leads when there is a link in it: that is the one to ask the user about.
    bool open(const std::string& path, std::string& error, std::string& real);

    struct List {
        std::string error;
        std::string note;            // without git: why
        bool git = false;            // else a walk: build folders, build output and what looks like keys are left out
        std::vector<Listed> files;
    };
    List list();

    // bytes: when there is no file.error. Its Sha256 is checked.
    using OnFile = std::function<void(const Fetched& file, std::string& bytes)>;
    // Calls onFile for each path, in order; Fetched::at is its index. maxSize: larger ones are an error of their own. False: error, and not all came.
    bool read(const std::vector<std::string>& paths, std::size_t maxSize, const OnFile& onFile, std::string& error);

    // Which of these files git ignores there. git: false when it can't say (no repository). False: error.
    bool ignored(const std::vector<std::string>& paths, std::vector<std::string>& found, bool& git, std::string& error);

    // What became of a change. But for Done, nothing was changed on the host.
    struct Change {
        enum class Is { Done, Conflict, Failed };

        Is is = Is::Failed;
        std::string sum;      // of what is there now; empty: no file
        std::string stamp;    // with it
        bool other = false;   // Conflict: a link, a folder or the like is there
        std::string error;    // Failed. After a lost connection the change may have been made: asking again is safe
    };
    // old: the Sha256 of what it replaces; empty: a new file. executable: for a new one, the others keep their mode.
    Change write(const std::string& path, const std::string& old, const std::string& bytes, bool executable = false);
    Change remove(const std::string& path, const std::string& old);
    Change rename(const std::string& from, const std::string& to, const std::string& old);
    Change removeFolder(const std::string& path);   // an empty one

    // From any thread: what runs, and all that follows, fails.
    void cancel();
    // Nothing can be asked any more: cancelled, or the connection is lost.
    bool ended() const;

private:
    struct State;

    // What comes until "result". onData: false when it makes no sense. True: `fields` is the result.
    bool answer(const std::function<bool(const std::string& data)>& onData, mcp::JsonReply& fields, std::string& error);
    Change change(const std::string& type, const std::string& fields, const std::string& bytes);
    void fail(const std::string& problem);

    Agent& agent_;
    std::mutex one_;   // one request at a time
    std::shared_ptr<State> state_;
    std::uint32_t job_ = 0;
};

// Tells what changes in such a folder on the host, whoever does it: also what HostFolder writes there.
class HostWatch {
public:
    // On the agent's thread; they must not block, nor free the watch.
    struct Events {
        // Each file as it is listed now, or as Kind::Gone when it isn't any more.
        std::function<void(std::vector<Listed> files)> changed;
        // Why the host looks for itself every few seconds from now on; said at the start or later.
        std::function<void(const std::string& reason)> polling;
        // Nothing more comes. The connection may be lost too.
        std::function<void(const std::string& error)> ended;
    };

    // The agent outlives it.
    explicit HostWatch(Agent& agent);
    ~HostWatch();   // no event comes after it
    HostWatch(const HostWatch&) = delete;
    HostWatch& operator=(const HostWatch&) = delete;

    // Blocks until nothing is missed any more: what is listed after that is complete. False: error, and no event.
    bool start(const std::string& path, Events events, std::string& error);

private:
    struct State;

    Agent& agent_;
    std::shared_ptr<State> state_;
    std::uint32_t job_ = 0;
};

} // namespace remote
