#include "remote/git.h"

#include "remote/process.h"

#include <condition_variable>
#include <deque>
#include <optional>
#include <stdexcept>
#include <utility>

namespace remote {

namespace {

struct Question {
    std::uint32_t id = 0;
    std::string prompt;
};

// The host's text, for a dialog: no control characters but line ends, and only whole characters.
std::string shownPrompt(const std::string& text) {
    std::string out;
    for (const char c : text.substr(0, HostGit::kMaxPrompt)) {
        const unsigned char byte = static_cast<unsigned char>(c);
        out += byte == '\n' || (byte >= 0x20 && byte != 0x7F) ? c : ' ';
    }
    const std::string quoted = "{\"text\":" + mcp::jsonQuote(out) + "}";
    json5::document doc;
    return json5::from_string(quoted, doc) ? std::string("(a question that can't be shown)") : std::string(mcp::jget(doc, "text").get_c_str(""));
}

} // namespace

struct HostGit::Running {
    std::mutex mutex;
    std::condition_variable changed;
    git::Output output;
    std::size_t maxOutput = 0;
    std::deque<Question> questions;
    std::uint32_t job = 0;
    bool tooLong = false;
    bool stopped = false;
    bool ended = false;
};

// Not Running itself: that is the agent's too, which must not own itself.
class HostGit::Ending : public git::RunningThere {
public:
    Ending(std::shared_ptr<Agent> agent, std::shared_ptr<Running> state) : agent_(std::move(agent)), state_(std::move(state)) {}
    void kill() override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->ended) {
            agent_->cancel(state_->job);
        }
    }

private:
    const std::shared_ptr<Agent> agent_;
    const std::shared_ptr<Running> state_;
};

struct HostGit::Watching {
    std::mutex mutex;   // held while `tell` is called
    std::condition_variable changed;
    std::function<void()> tell;
    std::string error;
    bool started = false;
    bool ended = false;
};

HostGit::HostGit(std::shared_ptr<Agent> agent) : agent_(std::move(agent)) {
    if (agent_ == nullptr) {
        throw std::runtime_error("HostGit::HostGit: no agent");
    }
}

HostGit::~HostGit() {
    stop();
}

void HostGit::stop() {
    std::shared_ptr<Watching> watching;
    std::uint32_t watchJob = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        for (const std::shared_ptr<Running>& running : running_) {
            {
                std::lock_guard<std::mutex> own(running->mutex);
                running->stopped = true;
                if (running->job != 0 && !running->ended) {
                    agent_->cancel(running->job);
                }
            }
            running->changed.notify_all();
        }
        watching = std::move(watching_);
        watching_.reset();
        watchJob = watchJob_;
        watchJob_ = 0;
    }
    if (watching != nullptr) {
        {
            std::lock_guard<std::mutex> own(watching->mutex);
            watching->tell = nullptr;
        }
        agent_->cancel(watchJob);
    }
}

git::Output HostGit::run(const git::Runner::Call& call) {
    git::Output refused;
    HostProcessOptions options;
    options.args = call.args;
    options.cwd = call.cwd;
    options.env = call.env;
    std::string fields = processFields(options, !call.input.empty());
    fields.pop_back();
    fields += ",\"unset\":[";
    for (std::size_t i = 0; i < call.unset.size(); ++i) {
        fields += (i == 0 ? "" : ",") + mcp::jsonQuote(call.unset[i]);
    }
    fields += std::string("],\"ask\":") + (call.ask ? "true}" : "false}");
    if (fields.size() > kMaxArguments) {
        refused.err = "too many files at once for a host: take fewer, or all of them";
        return refused;
    }
    const auto state = std::make_shared<Running>();
    state->maxOutput = call.maxOutput;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) {
            refused.err = "stopped";
            return refused;
        }
        std::lock_guard<std::mutex> own(state->mutex);
        state->job = agent_->open("process", fields, [state](Message& message) {
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                if (message.type == "data" && message.text("stream") == "err") {
                    if (state->output.err.size() + message.data.size() <= kMaxErrors) {
                        state->output.err += message.data;
                    }
                } else if (message.type == "data") {
                    if (state->maxOutput != 0 && state->output.out.size() + message.data.size() > state->maxOutput) {
                        state->tooLong = true;   // run() ends it
                    } else {
                        state->output.out += message.data;
                    }
                } else if (message.type == "ask") {
                    state->questions.push_back({static_cast<std::uint32_t>(message.field("id").get<double>(0)), shownPrompt(message.data)});
                } else if (message.type == "end") {
                    const std::string problem = message.text("error");
                    state->output.started = problem.empty();
                    state->output.exitCode = problem.empty() && !state->tooLong ? static_cast<int>(message.field("code").get<double>(-1)) : -1;
                    if (!problem.empty()) {
                        state->output.err += problem;
                    }
                    if (state->tooLong) {
                        state->output.err = "more than " + std::to_string(state->maxOutput >> 20) + " MB of output";
                    }
                    state->ended = true;
                }
            }
            state->changed.notify_all();
            return true;
        });
        if (state->job == 0) {
            refused.err = "not connected";
            return refused;
        }
        running_.insert(state);
    }
    if (call.started) {
        call.started(std::make_shared<Ending>(agent_, state));
    }
    if (!call.input.empty()) {
        agent_->write(state->job, call.input);
        agent_->send(state->job, "eof");
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    bool cut = false;
    for (;;) {
        state->changed.wait(lock, [&]() { return state->ended || state->stopped || !state->questions.empty() || (state->tooLong && !cut); });
        if (state->ended || state->stopped) {
            break;
        }
        if (state->tooLong) {
            cut = true;
            state->questions.clear();
            agent_->cancel(state->job);
            continue;
        }
        const Question question = std::move(state->questions.front());
        state->questions.pop_front();
        lock.unlock();
        const std::optional<std::string> answer = call.ask ? call.ask(question.prompt) : std::nullopt;
        agent_->send(state->job, "answer", "{\"id\":" + std::to_string(question.id) + (answer ? ",\"text\":" + mcp::jsonQuote(*answer) : std::string()) + "}");
        lock.lock();
    }
    git::Output result = std::move(state->output);
    if (!state->ended) {
        result = git::Output();
        result.err = "stopped";
    }
    lock.unlock();
    std::lock_guard<std::mutex> all(mutex_);
    running_.erase(state);
    return result;
}

bool HostGit::watch(const git::Repository& repository, std::function<void()> changed, std::string& error) {
    const auto state = std::make_shared<Watching>();
    state->tell = std::move(changed);
    std::string fields = "{\"folders\":[" + mcp::jsonQuote(repository.there.gitDir);
    if (repository.there.commonDir != repository.there.gitDir) {
        fields += "," + mcp::jsonQuote(repository.there.commonDir);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_ || watching_ != nullptr) {
            error = stopped_ ? "stopped" : "it is watched already";
            return false;
        }
        watchJob_ = agent_->open("gitwatch", fields + "]}", [state](Message& message) {
            {
                std::lock_guard<std::mutex> own(state->mutex);
                if (message.type == "end") {
                    state->ended = true;
                    state->error = message.text("error");
                } else if (message.type == "watching") {
                    state->started = true;
                } else if (message.type == "changed" && state->tell) {
                    state->tell();
                }
            }
            state->changed.notify_all();
            return true;
        });
        if (watchJob_ == 0) {
            error = "not connected";
            return false;
        }
        watching_ = state;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    state->changed.wait(lock, [&]() { return state->started || state->ended; });
    error = state->error;
    return state->started;
}

} // namespace remote
