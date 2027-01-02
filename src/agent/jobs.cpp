#include "jobs.h"

#include <mcp/json.h>

#include <chrono>
#include <filesystem>
#include <utility>

#include <cerrno>
#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace agent {

namespace {

constexpr const char* kPathMark = "codetools-path:";
constexpr std::size_t kMaxVersion = 200;

// Newest first where the name has a number: the first that is there is told.
const std::vector<std::vector<std::string>>& tools() {
    static const std::vector<std::vector<std::string>> names = {
        {"g++"}, {"clang++"}, {"cmake"}, {"ninja"}, {"make"}, {"git"},
        {"lldb-dap"}, {"lldb-dap-24", "lldb-dap-23", "lldb-dap-22", "lldb-dap-21", "lldb-dap-20"}, {"gdb"}};
    return names;
}

std::size_t numberIn(const json5::value& given, std::size_t otherwise) {
    const double number = given.is_number() ? given.get<double>() : -1;
    return number >= 1 && number <= 1e6 ? static_cast<std::size_t>(number) : otherwise;
}

build::TerminalCells cellsIn(const json5::value& columns, const json5::value& rows) {
    const build::TerminalCells usual;
    return {numberIn(columns, usual.columns), numberIn(rows, usual.rows)};
}

std::string typedIn(const remote::Message& message) {
    const std::string hex = message.text("hex");
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out += static_cast<char>(digit(hex[i]) * 16 + digit(hex[i + 1]));
    }
    return out;
}

std::string fieldsOf(mcp::ResultBuilder& builder) {
    return mcp::toJsonText(builder.finish());
}

} // namespace

void Job::end(const std::string& fields) {
    link_.send(channel_, "end", fields);
    link_.finish(channel_);
    ended_ = true;
}

bool runFor(const build::ProcessOptions& options, int seconds, std::vector<std::string>& lines, const std::atomic<bool>* killed) {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    int exitCode = -1;
    std::string error;
    build::Process process;
    if (!process.start(options, [&lines](const std::string& line) { lines.push_back(line); }, [&](int code) {
            std::lock_guard<std::mutex> lock(mutex);
            exitCode = code;
            done = true;
            changed.notify_all();
        }, error)) {
        return false;
    }
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        std::unique_lock<std::mutex> lock(mutex);
        while (!done && std::chrono::steady_clock::now() < until && (killed == nullptr || !*killed)) {
            changed.wait_for(lock, std::chrono::milliseconds(50));
        }
    }
    process.kill();
    process.wait();
    return exitCode == 0;
}

std::filesystem::path findTool(const std::string& name, const build::Environment& env, const std::atomic<bool>* killed) {
    static constexpr int kSeconds = 5;
    const std::filesystem::path found = build::findOnPath(name, env);
    // Not xcrun: without Xcode it opens a window that offers to install it.
    const std::filesystem::path asks = found.empty() && name == "lldb-dap" ? build::findOnPath("xcode-select", env) : std::filesystem::path();
    if (asks.empty()) {
        return found;
    }
    build::ProcessOptions options;
    options.args = {asks.string(), "-p"};
    options.env = env;
    std::vector<std::string> lines;
    if (!runFor(options, kSeconds, lines, killed) || lines.empty() || lines.front().empty() || lines.front()[0] != '/') {
        return {};
    }
    const std::filesystem::path file = std::filesystem::path(lines.front()) / "usr" / "bin" / name;
    std::error_code error;
    return std::filesystem::is_regular_file(file, error) && ::access(file.c_str(), X_OK) == 0 ? file : std::filesystem::path();
}

build::Environment loginEnvironment() {
    static constexpr int kSeconds = 5;
    build::Environment env = build::currentEnvironment();
    const auto shell = env.find("SHELL");
    if (shell == env.end() || shell->second.empty() || shell->second[0] != '/') {
        return env;
    }
    build::ProcessOptions options;
    options.args = {shell->second, "-l", "-c", std::string("printf '\\n") + kPathMark + "%s\\n' \"$PATH\""};
    options.env = env;
    options.errorLines = [](const std::string&) {};
    std::vector<std::string> lines;
    runFor(options, kSeconds, lines);
    const std::string mark = kPathMark;
    for (const std::string& line : lines) {
        if (line.rfind(mark + "/", 0) == 0) {
            env["PATH"] = line.substr(mark.size());
        }
    }
    return env;
}

void putFirst(build::Environment& env, const std::vector<std::string>& folders) {
    std::string path;
    for (const std::string& folder : folders) {
        if (!folder.empty() && folder[0] == '/' && folder.find(':') == std::string::npos) {
            path += (path.empty() ? "" : ":") + folder;
        }
    }
    if (!path.empty()) {
        const std::string old = env["PATH"];
        env["PATH"] = old.empty() ? path : path + ":" + old;
    }
}

ProcessJob::ProcessJob(remote::Link& link, const remote::Message& request, const build::Environment& env, const std::string& program) : Job(link, request.channel) {
    options_.env = env;
    options_.input = true;
    const json5::value args = request.field("args");
    if (args.is_array()) {
        for (const auto& arg : json5::array_view(args)) {
            if (arg.is_string() && options_.args.size() < kMaxArguments) {
                options_.args.emplace_back(arg.get_c_str(""));
            } else {
                problem_ = "an argument that is no text, or too many";
            }
        }
    }
    const std::string folder = request.text("cwd");
    if (options_.args.empty() || options_.args[0].empty() || folder.empty() || folder[0] != '/') {
        problem_ = "a program and its folder are needed";
    }
    options_.cwd = folder;
    const json5::value without = request.field("unset");
    if (without.is_array()) {
        for (const auto& name : json5::array_view(without)) {
            options_.env->erase(name.get_c_str(""));
        }
    }
    const json5::value variables = request.field("env");
    if (variables.is_object()) {
        for (const auto& [name, value] : json5::object_view(variables)) {
            const std::string key(name);
            if (key.empty() || key.find('=') != std::string::npos || !value.is_string()) {
                problem_ = "a variable that can't be set";
            } else {
                (*options_.env)[key] = value.get_c_str("");
            }
        }
    }
    const json5::value terminal = request.field("terminal");
    if (terminal.is_object()) {
        options_.terminal = cellsIn(mcp::jget(terminal, "columns"), mcp::jget(terminal, "rows"));
        options_.env->emplace("TERM", "xterm-256color");
    }
    const auto send = [this](const char* stream) {
        return [this, fields = std::string("{\"stream\":\"") + stream + "\"}"](const char* data, std::size_t size) { link_.sendData(channel_, "data", data, size, fields); };
    };
    options_.rawOutput = send("out");
    options_.rawErrors = send("err");
    inputEnds_ = !options_.terminal && !request.field("input").get_bool(false);
    if (request.field("ask").get_bool(false)) {
        questions_ = std::make_unique<Questions>(process_, [this](std::uint32_t id, const std::string& prompt) {
            link_.sendData(channel_, "ask", prompt.data(), prompt.size(), "{\"id\":" + std::to_string(id) + "}");
        });
        if (!questions_->open(program, *options_.env)) {
            questions_.reset();   // git fails with its own message where it would have asked
        }
    }
    worker_ = std::thread(&ProcessJob::run, this);
}

ProcessJob::~ProcessJob() {
    kill();
    worker_.join();
}

void ProcessJob::kill() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed_ = true;
    }
    changed_.notify_all();
    process_.kill();
    if (questions_) {
        questions_->removeFiles();
    }
}

bool ProcessJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
        return true;
    }
    if (message.type == "answer") {
        const json5::value text = message.field("text");
        if (questions_) {
            questions_->answer(static_cast<std::uint32_t>(message.field("id").get<double>(0)), text.is_string() ? std::optional<std::string>(text.get_c_str("")) : std::nullopt);
        }
        return true;
    }
    if (message.type == "resize") {
        process_.resize(cellsIn(message.field("columns"), message.field("rows")));
        return true;
    }
    if (message.type == "typed") {
        std::string text = typedIn(message);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (typedBytes_ + text.size() > kMaxTyped) {
                return true;
            }
            typedBytes_ += text.size();
            typed_.push_back(std::move(text));
        }
        changed_.notify_all();
        return true;
    }
    if (message.type != "data" && message.type != "eof") {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (message.type == "eof") {
            inputEnds_ = true;
        } else {
            input_.push_back(std::move(message.data));
        }
    }
    changed_.notify_all();
    return message.type == "eof";
}

void ProcessJob::run() {
    std::string error = problem_;
    int code = 0;
    if (error.empty() && process_.start(options_, {}, [&code](int exitCode) { code = exitCode; }, error)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (killed_) {   // before there was something to kill
                process_.kill();
            }
        }
        if (options_.terminal) {
            link_.send(channel_, "started", "{\"pid\":" + std::to_string(process_.pid()) + "}");
        }
        std::unique_lock<std::mutex> lock(mutex_);
        bool open = true;
        while (process_.running()) {
            changed_.wait_for(lock, std::chrono::milliseconds(50), [&]() { return killed_ || !input_.empty() || !typed_.empty() || (inputEnds_ && open); });
            if (!input_.empty()) {
                const std::string piece = std::move(input_.front());
                input_.pop_front();
                lock.unlock();
                process_.write(piece);
                link_.consumed(channel_, piece.size());
                lock.lock();
            } else if (!typed_.empty()) {
                const std::string piece = std::move(typed_.front());
                typed_.pop_front();
                typedBytes_ -= piece.size();
                lock.unlock();
                process_.write(piece);
                lock.lock();
            } else if (inputEnds_ && open) {
                process_.closeInput();
                open = false;
            } else if (killed_) {
                break;
            }
        }
        lock.unlock();
        process_.wait();
    }
    if (questions_) {
        questions_->close();
    }
    mcp::ResultBuilder fields(error.empty());
    if (error.empty()) {
        fields.num("code", code).boolean("killed", code == build::Process::kKilledExitCode);
    } else {
        fields.str("error", error);
    }
    end(fieldsOf(fields));
}

TerminalJob::TerminalJob(remote::Link& link, const remote::Message& request) : Job(link, request.channel), size_(cellsIn(request.field("columns"), request.field("rows"))) {
    worker_ = std::thread(&TerminalJob::run, this);
}

TerminalJob::~TerminalJob() {
    kill();
    worker_.join();
}

void TerminalJob::kill() {
    std::lock_guard<std::mutex> lock(mutex_);
    killed_ = true;
}

bool TerminalJob::message(remote::Message& message) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (message.type == "kill") {
        killed_ = true;
    } else if (message.type == "done") {
        done_ = true;
    } else if (message.type == "resize") {
        size_ = cellsIn(message.field("columns"), message.field("rows"));
        resized_ = true;
    } else if (message.type == "typed") {
        const std::string text = typedIn(message);
        if (typed_.size() + text.size() <= ProcessJob::kMaxTyped) {
            typed_ += text;
        }
    }
    return true;
}

void TerminalJob::run() {
    int master = -1;
    int slave = -1;   // held open: without anyone at that side, reading ends
    std::string name;
    std::string error;
    if (!build::openTerminal(size_, master, slave, name, error)) {
        mcp::ResultBuilder fields(false);
        fields.str("error", error);
        end(fieldsOf(fields));
        return;
    }
    ::fcntl(master, F_SETFL, ::fcntl(master, F_GETFL) | O_NONBLOCK);
    mcp::ResultBuilder started(true);
    started.str("name", name);
    link_.send(channel_, "started", fieldsOf(started));
    std::string typing;
    auto heard = std::chrono::steady_clock::now();
    for (bool open = true; open;) {
        bool done = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (killed_) {
                break;
            }
            done = done_;
            if (typing.empty()) {
                typing.swap(typed_);
            }
            if (std::exchange(resized_, false)) {
                build::resizeTerminal(master, size_);
            }
        }
        pollfd file{master, static_cast<short>(typing.empty() ? POLLIN : POLLIN | POLLOUT), 0};
        ::poll(&file, 1, kPollMs);
        const auto now = std::chrono::steady_clock::now();
        if ((file.revents & POLLIN) != 0) {
            char buffer[16384];
            const ssize_t got = ::read(master, buffer, sizeof(buffer));
            if (got > 0) {
                open = link_.sendData(channel_, "data", buffer, static_cast<std::size_t>(got), "{\"stream\":\"out\"}");
                heard = std::chrono::steady_clock::now();
            }
        } else if (done && now - heard > std::chrono::milliseconds(kQuietMs)) {
            open = false;
        }
        if (!typing.empty() && (file.revents & POLLOUT) != 0) {
            const ssize_t wrote = ::write(master, typing.data(), typing.size());
            typing.erase(0, wrote > 0 ? static_cast<std::size_t>(wrote) : 0);
        } else if (!typing.empty() && (file.revents & POLLIN) == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));   // it doesn't read
        }
    }
    bool killed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        killed = killed_;
    }
    const pid_t program = killed ? ::tcgetpgrp(master) : -1;
    if (program > 1 && program != ::getpgrp()) {
        ::kill(-program, SIGKILL);
    }
    ::close(slave);
    ::close(master);
    end("{}");
}

ToolsJob::ToolsJob(remote::Link& link, const remote::Message& request, const build::Environment& env) : Job(link, request.channel), env_(env) {
    worker_ = std::thread(&ToolsJob::run, this);
}

ToolsJob::~ToolsJob() {
    kill();
    worker_.join();
}

bool ToolsJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
    }
    return true;
}

void ToolsJob::kill() {
    killed_ = true;
}

void ToolsJob::run() {
    // All at once: one that hangs costs its own time only.
    std::vector<std::thread> asked;
    for (const std::vector<std::string>& names : tools()) {
        asked.emplace_back([this, &names]() {
            for (const std::string& name : names) {
                const std::filesystem::path path = findTool(name, env_, &killed_);
                if (path.empty()) {
                    continue;
                }
                build::ProcessOptions options;
                options.args = {path.string(), "--version"};
                options.env = env_;
                std::vector<std::string> lines;
                runFor(options, kSeconds, lines, &killed_);
                std::string version;
                for (const std::string& line : lines) {
                    if (version.empty() && line.find_first_of("0123456789") != std::string::npos) {
                        version = line.substr(0, kMaxVersion);
                    }
                }
                mcp::ResultBuilder fields;
                fields.str("name", name).str("path", path.string()).str("version", version);
                link_.send(channel_, "tool", fieldsOf(fields));
                return;
            }
        });
    }
    for (std::thread& one : asked) {
        one.join();
    }
    end("{}");
}

} // namespace agent
