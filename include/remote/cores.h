// Core dumps on a host: where they are, and how a program there comes to leave one (docs/remote-host-plan.md, RH-4).
#pragma once

#include "remote/agent.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace remote {

struct HostCore {
    static constexpr std::size_t kMost = 200;   // listed

    std::string path;            // there
    std::uint64_t size = 0;      // bytes
    std::int64_t changed = 0;    // seconds since 1970
    bool packed = false;         // systemd's, compressed: a debugger can't open it

    std::string name() const { return path.substr(path.rfind('/') + 1); }
};

// The core dumps the user may read, the newest first: in `folder` (the project's, there) and below it, and where the system puts them.
// windowsFolder: for WSL, whose system gives them to Windows: that folder, by its name here; empty: none. Blocking; cancel ends it.
std::vector<HostCore> coresOn(const std::shared_ptr<Agent>& agent, const std::string& home, const std::string& folder, const std::string& windowsFolder, const std::atomic<bool>& cancel,
                              std::string& problem);

// How the user unpacks a packed one: the command to type there. Empty: its name doesn't say which it is.
std::string unpackCommand(const HostCore& core);

// Starts `args` so that a crash may leave a core dump, which most systems switch off.
std::vector<std::string> leavingCores(const std::vector<std::string>& args);

} // namespace remote
