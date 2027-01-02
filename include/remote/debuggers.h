// The debugger for a program on a host: which one, and dbg::DapSession over it (docs/remote-host-plan.md, RH-4).
#pragma once

#include "remote/host.h"
#include "remote/process.h"

#include <dbg/dapsession.h>

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace remote {

// What the agent's "tools" job found; not trusted.
struct HostTool {
    std::string name;      // "gdb", "lldb-dap-20"
    std::string path;
    std::string version;   // the line with it: "GNU gdb (Ubuntu 15.1-1ubuntu1~24.04.1) 15.1"
};
// Asks the host. Blocking; cancel ends it. problem: why there is no answer.
std::vector<HostTool> toolsOn(const std::shared_ptr<Agent>& agent, const std::atomic<bool>& cancel, std::string& problem);

struct HostDebugger {
    static constexpr std::size_t kLldb = 20;   // the first versions that can do what DapSession asks for
    static constexpr std::size_t kGdb = 14;

    dbg::DapSession::Adapter adapter = dbg::DapSession::Adapter::Lldb;
    std::string program;   // a full path, or a name on the PATH there
};
// The setting CodeTools.remote.debuggers: "Dev box = gdb; Ubuntu = /opt/llvm/bin/lldb-dap". What it has for that host; empty: nothing.
std::string debuggerSetting(const std::string& setting, const std::string& host);
// wanted: debuggerSetting(), taken whatever its version is. Else lldb-dap, the newest that will do, else gdb. nullopt: none, and what to install.
std::optional<HostDebugger> chooseDebugger(const std::vector<HostTool>& tools, const std::string& wanted, std::string& error);

// Not on a Mac: lldb-dap starts a copy of itself in the terminal and attaches to it, and macOS refuses that for Xcode's (no get-task-allow).
bool debugsInTerminal(const HostInfo& host);

// terminal: where the program runs; nullptr: it has none, and gets no input.
// map: the project, for a program built there. nullopt: one built here, whose debug information has this computer's file names.
std::unique_ptr<dbg::DapSession> debugSession(std::shared_ptr<Agent> agent, const HostDebugger& debugger, const std::string& cwd, const std::optional<PathMap>& map,
                                              std::shared_ptr<dbg::ProgramTerminal> terminal = nullptr);

// The host's own variables with `changes` put in, as dbg::LaunchOptions has them. Blocking. Empty, with `error`: they can't be read.
std::vector<std::string> hostEnvironment(const std::shared_ptr<Agent>& agent, const std::string& cwd, const std::vector<std::pair<std::string, std::string>>& changes,
                                         const std::atomic<bool>& cancel, std::string& error);

} // namespace remote
