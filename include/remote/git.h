// git on a host, for the folder of the user's that is open (docs/remote-host-plan.md, RH-6e): runs it through the agent, passes on what git and
// ssh there ask, and tells when something in .git changes.
#pragma once

#include "remote/agent.h"

#include <git/client.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

namespace remote {

class HostGit : public git::Runner {
public:
    static constexpr std::size_t kMaxArguments = 48u * 1024u;   // as sent, in all: they go in one message (Link::kMaxHeader)
    static constexpr std::size_t kMaxErrors = 64u * 1024u;
    static constexpr std::size_t kMaxPrompt = 4096;

    explicit HostGit(std::shared_ptr<Agent> agent);
    ~HostGit() override;   // stop(); nobody may be in run()
    HostGit(const HostGit&) = delete;
    HostGit& operator=(const HostGit&) = delete;

    // Call::ask runs on the calling thread.
    git::Output run(const git::Runner::Call& call) override;
    // The calls return at once; what they started on the host is ended there.
    void stop() override;

    // Once. changed: on the agent's thread, it must not block; not after stop(). Blocks until nothing is missed any more. False: error.
    bool watch(const git::Repository& repository, std::function<void()> changed, std::string& error);

private:
    struct Running;
    class Ending;
    struct Watching;

    const std::shared_ptr<Agent> agent_;
    std::mutex mutex_;   // the rest
    std::set<std::shared_ptr<Running>> running_;
    std::shared_ptr<Watching> watching_;
    std::uint32_t watchJob_ = 0;
    bool stopped_ = false;
};

} // namespace remote
