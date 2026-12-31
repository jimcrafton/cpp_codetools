#include "remote/process.h"

#include "../build/lines.h"
#include "remote/work.h"

#include <paths/paths.h>

#include <condition_variable>
#include <mutex>

namespace remote {

std::string processFields(const HostProcessOptions& options, bool input) {
    std::string fields = "{\"args\":[";
    for (std::size_t i = 0; i < options.args.size(); ++i) {
        fields += (i == 0 ? "" : ",") + mcp::jsonQuote(options.args[i]);
    }
    fields += "],\"cwd\":" + mcp::jsonQuote(options.cwd) + ",\"env\":{";
    for (std::size_t i = 0; i < options.env.size(); ++i) {
        fields += (i == 0 ? "" : ",") + mcp::jsonQuote(options.env[i].first) + ":" + mcp::jsonQuote(options.env[i].second);
    }
    return fields + (input ? "},\"input\":true}" : "}}");
}

struct HostProcess::State {
    std::mutex mutex;   // held while a handler runs
    std::condition_variable changed;
    build::ProcessOptions lines;   // the line limits
    build::LineHandler onLine;
    ExitHandler onExit;
    build::LineReader out;
    build::LineReader err;
    std::uint32_t job = 0;
    bool ended = false;
};

HostProcess::~HostProcess() {
    kill();
    if (state_) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->onLine = nullptr;
        state_->onExit = nullptr;
        state_->lines.oversizeLine = nullptr;
    }
}

bool HostProcess::start(std::shared_ptr<Agent> agent, const HostProcessOptions& options, build::LineHandler onLine, ExitHandler onExit, std::string& error) {
    if (running()) {
        throw std::runtime_error("HostProcess::start: one is running");
    }
    const auto state = std::make_shared<State>();
    state->lines.maxLineBytes = options.maxLineBytes;
    state->lines.oversizeLine = options.oversizeLine;
    state->onLine = std::move(onLine);
    state->onExit = std::move(onExit);
    for (build::LineReader* reader : {&state->out, &state->err}) {
        reader->handler = &state->onLine;
        reader->options = &state->lines;
    }
    const std::uint32_t job = agent == nullptr ? 0 : agent->open("process", processFields(options, false), [state](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (message.type == "data") {
            (message.text("stream") == "err" ? state->err : state->out).add(message.data.data(), message.data.size());
        } else if (message.type == "end") {
            state->out.deliver(true);
            state->err.deliver(true);
            if (state->onExit) {
                const std::string problem = message.text("error");
                const bool killed = message.field("killed").get_bool(false);
                state->onExit(!problem.empty() ? -1 : killed ? build::Process::kKilledExitCode : static_cast<int>(message.field("code").get<double>(-1)), problem);
            }
            state->ended = true;
            state->changed.notify_all();
        }
        return true;
    });
    if (job == 0) {
        error = "not connected";
        return false;
    }
    state->job = job;
    state_ = state;
    agent_ = std::move(agent);
    return true;
}

void HostProcess::kill() {
    if (running()) {
        agent_->cancel(state_->job);
    }
}

void HostProcess::wait() {
    if (state_) {
        std::unique_lock<std::mutex> lock(state_->mutex);
        state_->changed.wait(lock, [this]() { return state_->ended; });
    }
}

bool HostProcess::running() const {
    if (!state_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    return !state_->ended;
}

PathMap::PathMap(const std::filesystem::path& local, std::string remote) : local_(local.lexically_normal()), remote_(std::move(remote)) {
    if (!local_.has_filename() && local_.has_relative_path()) {
        local_ = local_.parent_path();   // "D:/a/" is "D:/a"
    }
    while (remote_.size() > 1 && remote_.back() == '/') {
        remote_.pop_back();
    }
}

std::string PathMap::toRemote(const std::filesystem::path& local) const {
    const std::filesystem::path file = local.lexically_normal();
    if (!paths::isUnder(file.wstring(), local_.wstring())) {
        return {};
    }
    // By length: the folder may be spelled with other capitals.
    std::string relative = file.generic_u8string().substr(local_.generic_u8string().size());
    while (!relative.empty() && relative.front() == '/') {
        relative.erase(0, 1);
    }
    while (!relative.empty() && relative.back() == '/') {
        relative.pop_back();
    }
    return relative.empty() ? remote_ : remote_ + "/" + relative;
}

std::filesystem::path PathMap::toLocal(const std::string& remote) const {
    // As text: a Windows path type would take a '\' or a ':' in a Linux name for its own.
    std::vector<std::string> parts;
    for (std::size_t at = 0; at <= remote.size();) {
        const std::size_t end = remote.find('/', at) == std::string::npos ? remote.size() : remote.find('/', at);
        const std::string part = remote.substr(at, end - at);
        if (part == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        at = end + 1;
    }
    std::string path = remote.empty() || remote[0] != '/' ? std::string("?") : std::string();
    for (const std::string& part : parts) {
        path += "/" + part;
    }
    if (path == remote_) {
        return local_;
    }
    if (path.rfind(remote_ + "/", 0) != 0 || path.find_first_of("\\:", remote_.size()) != std::string::npos) {
        return {};
    }
    return (local_ / std::filesystem::u8path(path.substr(remote_.size() + 1))).lexically_normal();
}

} // namespace remote
