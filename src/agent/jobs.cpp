#include "jobs.h"

#include <mcp/json.h>

#include <chrono>
#include <filesystem>
#include <utility>

namespace agent {

namespace {

constexpr const char* kPathMark = "codetools-path:";
constexpr std::size_t kMaxVersion = 200;

// Newest first where the name has a number: the first that is there is told.
const std::vector<std::vector<std::string>>& tools() {
    static const std::vector<std::vector<std::string>> names = {
        {"g++"}, {"clang++"}, {"cmake"}, {"ninja"}, {"make"}, {"git"},
        {"lldb-dap", "lldb-dap-24", "lldb-dap-23", "lldb-dap-22", "lldb-dap-21", "lldb-dap-20"}, {"gdb"}};
    return names;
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

ProcessJob::ProcessJob(remote::Link& link, const remote::Message& request, const build::Environment& env) : Job(link, request.channel) {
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
    const auto send = [this](const char* stream) {
        return [this, fields = std::string("{\"stream\":\"") + stream + "\"}"](const char* data, std::size_t size) { link_.sendData(channel_, "data", data, size, fields); };
    };
    options_.rawOutput = send("out");
    options_.rawErrors = send("err");
    inputEnds_ = !request.field("input").get_bool(false);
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
}

bool ProcessJob::message(remote::Message& message) {
    if (message.type == "kill") {
        kill();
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
        std::unique_lock<std::mutex> lock(mutex_);
        bool open = true;
        while (process_.running()) {
            changed_.wait_for(lock, std::chrono::milliseconds(50), [&]() { return killed_ || !input_.empty() || (inputEnds_ && open); });
            if (!input_.empty()) {
                const std::string piece = std::move(input_.front());
                input_.pop_front();
                lock.unlock();
                process_.write(piece);
                link_.consumed(channel_, piece.size());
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
    mcp::ResultBuilder fields(error.empty());
    if (error.empty()) {
        fields.num("code", code).boolean("killed", code == build::Process::kKilledExitCode);
    } else {
        fields.str("error", error);
    }
    end(fieldsOf(fields));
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
                const std::filesystem::path path = build::findOnPath(name, env_);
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
                fields.str("name", names.front()).str("path", path.string()).str("version", version);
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
