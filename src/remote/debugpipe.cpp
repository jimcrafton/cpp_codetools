#include "remote/debugpipe.h"

#include <mutex>
#include <utility>

namespace remote {

namespace {

void keepEnd(std::string& text, const char* data, std::size_t size) {
    text.append(data, size);
    if (text.size() > AgentPipe::kMaxErrorText) {
        text.erase(0, text.size() - AgentPipe::kMaxErrorText);
    }
}

} // namespace

struct AgentPipe::State {
    std::mutex mutex;   // held while an event runs
    Events events;
    std::string errors;
    std::uint32_t job = 0;
};

AgentPipe::AgentPipe(std::shared_ptr<Agent> agent, HostProcessOptions program) : agent_(std::move(agent)), program_(std::move(program)) {}

AgentPipe::~AgentPipe() {
    close();
}

bool AgentPipe::start(Events events, std::string& error) {
    if (state_) {
        throw std::runtime_error("AgentPipe::start: started already");
    }
    const auto state = std::make_shared<State>();
    state->events = std::move(events);
    const std::uint32_t job = agent_ == nullptr ? 0 : agent_->open("process", processFields(program_, true), [state](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (message.type == "data") {
            if (message.text("stream") == "err") {
                keepEnd(state->errors, message.data.data(), message.data.size());
            } else if (state->events.data) {
                state->events.data(message.data.data(), message.data.size());
            }
        } else if (message.type == "end" && state->events.ended) {
            const std::string problem = message.text("error");
            state->events.ended(problem.empty() ? state->errors : problem);
        }
        return true;
    });
    if (job == 0) {
        error = "not connected";
        return false;
    }
    state->job = job;
    state_ = state;
    return true;
}

bool AgentPipe::write(const std::string& data) {
    return state_ && agent_->write(state_->job, data);
}

void AgentPipe::close() {
    if (!state_) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->events = {};
    }
    agent_->cancel(state_->job);
}

LocalPipe::LocalPipe(build::ProcessOptions program) : program_(std::move(program)) {}

LocalPipe::~LocalPipe() {
    close();
}

bool LocalPipe::start(Events events, std::string& error) {
    program_.input = true;
    program_.lowPriority = false;
    program_.rawOutput = std::move(events.data);
    program_.rawErrors = [this](const char* data, std::size_t size) { keepEnd(errors_, data, size); };
    return process_.start(program_, nullptr, [this, ended = std::move(events.ended)](int) { ended(errors_); }, error);
}

bool LocalPipe::write(const std::string& data) {
    return process_.write(data);
}

void LocalPipe::close() {
    process_.kill();
    process_.wait();
}

} // namespace remote
