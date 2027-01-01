#include "remote/terminal.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

namespace remote {

namespace {

constexpr std::size_t kMaxProblem = 500;

std::string cells(HostTerminal::Size size) {
    return "{\"columns\":" + std::to_string(size.columns) + ",\"rows\":" + std::to_string(size.rows) + "}";
}

// The host's words, on the screen: no control characters.
std::string line(std::string text) {
    text.resize(text.size() < kMaxProblem ? text.size() : kMaxProblem);
    for (char& c : text) {
        c = static_cast<unsigned char>(c) < 32 || c == 127 ? ' ' : c;
    }
    return "\r\n" + text + "\r\n";
}

// It goes into gdb's console as it is.
bool isTerminalName(const std::string& name) {
    return name.rfind("/dev/", 0) == 0 && name.size() < 100 &&
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/._-") == std::string::npos;
}

} // namespace

struct HostTerminal::State {
    struct Piece {
        std::uint32_t job;
        std::string data;
    };
    std::mutex mutex;
    std::condition_variable changed;
    Size size;
    std::deque<Piece> pieces;
    std::uint32_t job = 0;
    bool used = false;       // a program was asked for
    bool debugger = false;   // a debugger starts the program: the job is only the terminal
    bool started = false;
    std::uint32_t pid = 0;
    std::string name;
    std::string problem;
    std::optional<int> jobCode;
    std::optional<int> toldCode;   // the debugger's
    bool over = false;       // no more pieces come
    bool closing = false;
};

HostTerminal::HostTerminal(std::shared_ptr<Agent> agent) : agent_(std::move(agent)), state_(std::make_shared<State>()) {}

HostTerminal::~HostTerminal() {
    close();
}

void HostTerminal::show(Size size, BytesHandler onBytes, ExitHandler onExit) {
    if (shower_.joinable()) {
        throw std::runtime_error("HostTerminal::show: it is shown already");
    }
    state_->size = size;
    shower_ = std::thread([state = state_, agent = agent_, onBytes = std::move(onBytes), onExit = std::move(onExit)]() {
        std::unique_lock<std::mutex> lock(state->mutex);
        for (;;) {
            state->changed.wait(lock, [&]() { return state->closing || state->over || !state->pieces.empty(); });
            if (state->closing || state->pieces.empty()) {
                break;
            }
            const State::Piece piece = std::move(state->pieces.front());
            state->pieces.pop_front();
            const bool drained = state->pieces.empty();
            lock.unlock();
            onBytes(piece.data, drained);
            agent->consumed(piece.job, piece.data.size());
            lock.lock();
        }
        const std::string problem = state->closing ? std::string() : state->problem;
        const int code = state->closing ? build::Process::kKilledExitCode : state->toldCode ? *state->toldCode : state->jobCode.value_or(build::Process::kKilledExitCode);
        lock.unlock();
        if (!problem.empty()) {
            onBytes(line(problem), true);
        }
        onExit(code);
    });
}

void HostTerminal::type(std::string_view text) {
    std::uint32_t job = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        job = state_->over || state_->closing ? 0 : state_->job;
    }
    while (job != 0 && !text.empty()) {
        const std::size_t size = text.size() < kTypedPiece ? text.size() : kTypedPiece;
        std::string hex;   // JSON text has no control characters here
        for (const char c : text.substr(0, size)) {
            hex += "0123456789abcdef"[static_cast<unsigned char>(c) >> 4];
            hex += "0123456789abcdef"[static_cast<unsigned char>(c) & 15];
        }
        agent_->send(job, "typed", "{\"hex\":\"" + hex + "\"}");
        text.remove_prefix(size);
    }
}

void HostTerminal::resize(Size size) {
    std::uint32_t job = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->size = size;
        job = state_->over ? 0 : state_->job;
    }
    if (job != 0) {
        agent_->send(job, "resize", cells(size));
    }
}

void HostTerminal::close() {
    std::uint32_t job = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->closing = true;
        job = state_->over ? 0 : state_->job;
        for (const State::Piece& piece : state_->pieces) {
            agent_->consumed(piece.job, piece.data.size());
        }
        state_->pieces.clear();
    }
    state_->changed.notify_all();
    if (job != 0) {
        agent_->cancel(job);
    }
    if (shower_.joinable()) {
        shower_.join();
    }
}

bool HostTerminal::running() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->used && !state_->over && !state_->closing;
}

bool HostTerminal::begin(const std::string& type, std::string fields, std::string& error) {
    if (fields.size() > Link::kMaxHeader - 1024) {
        error = "its arguments and variables are too long";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->used || state_->closing || state_->over) {
            error = "its terminal was closed";
            return false;
        }
        state_->used = true;
        state_->debugger = type == "terminal";
        fields.pop_back();
        fields += (fields.size() > 1 ? "," : "") + (state_->debugger ? cells(state_->size).substr(1) : "\"terminal\":" + cells(state_->size) + "}");
    }
    const std::uint32_t job = agent_ == nullptr ? 0 : agent_->open(type, fields, [state = state_](Message& message) {
        std::unique_lock<std::mutex> lock(state->mutex);
        bool done = true;
        if (message.type == "data") {
            if (!state->closing && !message.data.empty()) {
                state->pieces.push_back({message.channel, std::move(message.data)});
                done = false;
            }
        } else if (message.type == "started") {
            const json5::value pid = message.field("pid");
            const double number = pid.is_number() ? pid.get<double>() : 0;
            state->pid = number >= 1 && number <= 4294967295.0 ? static_cast<std::uint32_t>(number) : 0;
            state->name = message.text("name");
            state->started = true;
        } else if (message.type == "end") {
            const json5::value code = message.field("code");
            state->problem = message.text("error");
            const double number = code.is_number() ? code.get<double>() : -1.0;
            if (code.is_number() && number >= -2147483648.0 && number <= 2147483647.0) {
                state->jobCode = static_cast<int>(number);
            }
            state->over = true;
        }
        lock.unlock();
        state->changed.notify_all();
        return done;
    });
    bool closed = false;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->job = job;
        state_->over = state_->over || job == 0;
        closed = state_->closing;
    }
    state_->changed.notify_all();
    if (job == 0) {
        error = "not connected";
        return false;
    }
    if (closed) {   // meanwhile
        agent_->cancel(job);
    }
    return true;
}

bool HostTerminal::start(const HostProcessOptions& program, std::string& error) {
    return begin("process", processFields(program, false), error);
}

bool HostTerminal::waitForStart(const std::function<bool()>& stopped, std::string& error) {
    static constexpr std::chrono::milliseconds kPoll{50};
    const auto until = std::chrono::steady_clock::now() + kStart;
    std::unique_lock<std::mutex> lock(state_->mutex);
    while (!state_->started && !state_->over && !state_->closing) {
        lock.unlock();
        const bool enough = stopped();
        lock.lock();
        if (enough || std::chrono::steady_clock::now() > until) {
            error = enough ? "stopped" : "the host didn't answer in time";
            return false;
        }
        state_->changed.wait_for(lock, kPoll);
    }
    if (!state_->started || state_->closing) {
        error = state_->closing ? "its terminal was closed" : state_->problem.empty() ? "it ended at once" : state_->problem;
        return false;
    }
    return true;
}

std::uint32_t HostTerminal::run(const Program& program, const std::function<bool()>& stopped, std::string& error) {
    HostProcessOptions options;
    options.args = program.args;
    options.cwd = program.cwd.empty() ? "/" : program.cwd;
    options.env = program.env;
    if (!begin("process", processFields(options, false), error) || !waitForStart(stopped, error)) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    error = state_->pid == 0 ? "it ended at once" : "";
    return state_->pid;
}

std::string HostTerminal::open(const std::function<bool()>& stopped, std::string& error) {
    if (!begin("terminal", "{}", error) || !waitForStart(stopped, error)) {
        return {};
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!isTerminalName(state_->name)) {
        error = "the host's terminal has no usable name";
        return {};
    }
    return state_->name;
}

void HostTerminal::ended(std::optional<int> exitCode) {
    std::uint32_t job = 0;
    bool debugger = false;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->over || state_->closing) {
            return;
        }
        state_->toldCode = state_->toldCode ? state_->toldCode : exitCode;
        state_->over = state_->job == 0;
        job = state_->job;
        debugger = state_->debugger;
    }
    state_->changed.notify_all();
    if (job != 0 && debugger) {
        agent_->send(job, "done");
    } else if (job != 0) {
        agent_->cancel(job);
    }
}

} // namespace remote
