#include "remote/debuggers.h"

#include "remote/cmakebackend.h"
#include "remote/debugpipe.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

namespace remote {

namespace {

constexpr std::size_t kMaxTools = 50;
constexpr std::size_t kMaxVariables = 1u << 20;   // bytes
constexpr std::chrono::milliseconds kPoll{50};

std::string trim(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t");
    return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool isLldb(const std::string& name) {
    return name.rfind("lldb-dap", 0) == 0;
}

// 0: it doesn't say. "Ubuntu LLVM version 20.1.2"; gdb's is the last word, after its package's.
std::size_t majorOf(const HostTool& tool) {
    const std::string word = "version ";
    std::size_t at = isLldb(tool.name) ? tool.version.find(word) : tool.version.find_last_of(" )");
    if (at == std::string::npos) {
        return 0;
    }
    std::size_t major = 0;
    for (at += isLldb(tool.name) ? word.size() : 1; at < tool.version.size() && std::isdigit(static_cast<unsigned char>(tool.version[at])) && major < 1000; ++at) {
        major = major * 10 + static_cast<std::size_t>(tool.version[at] - '0');
    }
    return major;
}

std::optional<HostDebugger> asWanted(const std::vector<HostTool>& tools, const std::string& wanted, std::string& error) {
    const std::string file = lower(wanted.substr(wanted.rfind('/') + 1));   // npos + 1 is 0
    HostDebugger debugger;
    if (file.find("lldb") != std::string::npos) {
        debugger.adapter = dbg::DapSession::Adapter::Lldb;
    } else if (file.find("gdb") != std::string::npos) {
        debugger.adapter = dbg::DapSession::Adapter::Gdb;
    } else {
        error = "\"" + wanted + "\" in Options, Remote Hosts, Debuggers is neither an lldb-dap nor a gdb";
        return std::nullopt;
    }
    if (wanted.find('/') != std::string::npos && wanted[0] != '/') {
        error = "\"" + wanted + "\" in Options, Remote Hosts, Debuggers must be a full path, or a name without a folder";
        return std::nullopt;
    }
    debugger.program = file == "lldb" ? "lldb-dap" : wanted;
    for (const HostTool& tool : tools) {
        if (tool.name == debugger.program) {
            debugger.program = tool.path;
            break;
        }
    }
    return debugger;
}

} // namespace

std::vector<HostTool> toolsOn(const std::shared_ptr<Agent>& agent, const std::atomic<bool>& cancel, std::string& problem) {
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<HostTool> tools;
        std::string problem;
        bool ended = false;
    };
    const auto state = std::make_shared<State>();
    const std::uint32_t job = agent->open("tools", "{}", [state](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (message.type == "tool" && state->tools.size() < kMaxTools) {
            state->tools.push_back({message.text("name"), message.text("path"), message.text("version")});
        } else if (message.type == "end") {
            state->problem = message.text("error");
            state->ended = true;
            state->changed.notify_all();
        }
        return true;
    });
    if (job == 0) {
        problem = "not connected";
        return {};
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->ended && !cancel) {
        state->changed.wait_for(lock, kPoll);
    }
    if (!state->ended) {
        lock.unlock();
        agent->cancel(job);
        problem = "stopped";
        return {};
    }
    problem = state->problem;
    return state->tools;
}

std::string debuggerSetting(const std::string& setting, const std::string& host) {
    for (std::size_t at = 0; at <= setting.size();) {
        const std::size_t end = setting.find(';', at);
        const std::string entry = setting.substr(at, end == std::string::npos ? end : end - at);
        at = end == std::string::npos ? setting.size() + 1 : end + 1;
        const std::size_t equals = entry.find('=');
        if (equals != std::string::npos && lower(trim(entry.substr(0, equals))) == lower(host)) {
            return trim(entry.substr(equals + 1));
        }
    }
    return {};
}

std::optional<HostDebugger> chooseDebugger(const std::vector<HostTool>& tools, const std::string& wanted, std::string& error) {
    if (!wanted.empty()) {
        return asWanted(tools, wanted, error);
    }
    const HostTool* lldb = nullptr;
    const HostTool* gdb = nullptr;
    std::string old;
    for (const HostTool& tool : tools) {
        const bool isGdb = tool.name == "gdb";
        if (!isGdb && !isLldb(tool.name)) {
            continue;
        }
        const HostTool*& best = isGdb ? gdb : lldb;
        if (majorOf(tool) < (isGdb ? HostDebugger::kGdb : HostDebugger::kLldb)) {
            old += (old.empty() ? "" : ", ") + tool.path + " (" + (tool.version.empty() ? "it doesn't say its version" : tool.version) + ")";
        } else if (best == nullptr || majorOf(tool) > majorOf(*best)) {
            best = &tool;
        }
    }
    if (lldb == nullptr && gdb == nullptr) {
        error = "it needs lldb-dap " + std::to_string(HostDebugger::kLldb) + " or later, or gdb " + std::to_string(HostDebugger::kGdb) + " or later, there: install the package lldb or gdb" +
                (old.empty() ? "" : ". Too old: " + old);
        return std::nullopt;
    }
    HostDebugger debugger;
    debugger.adapter = lldb != nullptr ? dbg::DapSession::Adapter::Lldb : dbg::DapSession::Adapter::Gdb;
    debugger.program = lldb != nullptr ? lldb->path : gdb->path;
    return debugger;
}

bool debugsInTerminal(const HostInfo& host) {
    return host.system != "Darwin";
}

std::unique_ptr<dbg::DapSession> debugSession(std::shared_ptr<Agent> agent, const HostDebugger& debugger, const std::string& cwd, const std::optional<PathMap>& map,
                                              std::shared_ptr<dbg::ProgramTerminal> terminal) {
    HostProcessOptions process;
    process.args = {debugger.program};
    if (debugger.adapter == dbg::DapSession::Adapter::Gdb) {
        process.args.insert(process.args.end(), {"-q", "-i", "dap"});
    }
    process.cwd = cwd;
    dbg::DapSession::Options options;
    options.adapter = debugger.adapter;
    options.terminal = std::move(terminal);
    options.connect = [agent = std::move(agent), process]() -> std::unique_ptr<dbg::DapPipe> { return std::make_unique<AgentPipe>(agent, process); };
    if (map) {
        options.toHost = [map = *map](const std::filesystem::path& file) { return map.toRemote(file); };
        options.toLocal = [map = *map](const std::string& file) { return map.toLocal(file); };
    }
    return std::make_unique<dbg::DapSession>(std::move(options));
}

std::vector<std::string> hostEnvironment(const std::shared_ptr<Agent>& agent, const std::string& cwd, const std::vector<std::pair<std::string, std::string>>& changes,
                                         const std::atomic<bool>& cancel, std::string& error) {
    const HostOutput got = runOnHost(agent, {"env", "-0"}, cwd, cancel, kMaxVariables);
    if (!got.ok()) {
        error = "the host's environment can't be read" + (got.problem.empty() ? std::string() : ": " + got.problem);
        return {};
    }
    std::map<std::string, std::string> all;
    for (std::size_t at = 0; at < got.out.size();) {
        std::size_t end = got.out.find('\0', at);
        end = end == std::string::npos ? got.out.size() : end;
        const std::string entry = got.out.substr(at, end - at);
        const std::size_t equals = entry.find('=');
        if (equals != std::string::npos && equals > 0) {
            all[entry.substr(0, equals)] = entry.substr(equals + 1);
        }
        at = end + 1;
    }
    for (const auto& [name, value] : changes) {
        all[name] = value;
    }
    std::vector<std::string> out;
    for (const auto& [name, value] : all) {
        out.push_back(name + "=" + value);
    }
    return out;
}

} // namespace remote
