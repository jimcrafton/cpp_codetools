#include "claudepanel/sidecar_host.h"

#include <paths/paths.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>

namespace claudepanel {

namespace {

std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

bool isCredentialName(const std::string& name) {
    const std::string u = upper(name);
    for (std::string_view v : SidecarHost::kCredentialVariables) {
        if (u == v) {
            return true;
        }
    }
    for (std::string_view p : SidecarHost::kCredentialPrefixes) {
        if (u.compare(0, p.size(), p) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

std::vector<std::string> credentialVariables(const build::Environment& env) {
    std::vector<std::string> found;
    for (const auto& [name, value] : env) {
        if (!value.empty() && isCredentialName(name)) {
            found.push_back(name);
        }
    }
    return found;
}

build::Environment sidecarEnvironment(const build::Environment& base, const std::string& apiKey) {
    // Built from scratch: an allowlist, not the current environment minus a list.
    build::Environment env;
    for (std::string_view name : SidecarHost::kInheritedVariables) {
        const auto found = base.find(std::string(name));   // case ignored, as Windows does
        if (found != base.end() && !found->second.empty()) {
            env[std::string(name)] = found->second;
        }
    }
    if (!apiKey.empty()) {
        env["ANTHROPIC_API_KEY"] = apiKey;
        env[std::string(SidecarHost::kApiKeyMarker)] = "1";
    }
    env["PYTHONUTF8"] = "1";
    env["PYTHONDONTWRITEBYTECODE"] = "1";
    return env;
}

std::string jsonQuote(std::string_view s) {
    const std::string clean = mcp::sanitizeUtf8(s);
    std::string out = "\"";
    for (char c : clean) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            out += c;
        }
    }
    out += '"';
    return out;
}

Message::Message(std::string_view type) : type_(type), body_("{\"type\":" + jsonQuote(type)) {}

Message& Message::str(std::string_view key, std::string_view value) {
    body_ += "," + jsonQuote(key) + ":" + jsonQuote(value);
    return *this;
}

Message& Message::num(std::string_view key, double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    body_ += "," + jsonQuote(key) + ":" + buffer;
    return *this;
}

Message& Message::boolean(std::string_view key, bool value) {
    body_ += "," + jsonQuote(key) + ":" + (value ? "true" : "false");
    return *this;
}

std::string Message::line() const {
    return body_ + "}";
}

const char* refusalText(Refusal refusal) {
    switch (refusal) {
    case Refusal::None:
        return "";
    case Refusal::NotRunning:
        return "Claude is not running.";
    case Refusal::NotReady:
        return "Claude is still starting.";
    case Refusal::TurnRunning:
        return "Claude is still answering the last prompt.";
    case Refusal::LimitReached:
        return "The Claude usage limit is reached. Nothing more is sent until it resets.";
    case Refusal::PaidUsageDetected:
        return "Stopped: the engine reported pay-as-you-go usage. Check Settings > Usage on claude.ai, then restart "
               "the IDE.";
    case Refusal::WriteFailed:
        return "Claude stopped unexpectedly.";
    case Refusal::NotThroughSend:
        return "Prompts and limit changes go through prompt() and clearLimit().";
    }
    return "";
}

SidecarHost::SidecarHost(EventHandler handler) : handler_(std::move(handler)) {}

SidecarHost::~SidecarHost() {
    shutdown();
}

bool SidecarHost::start(const SidecarConfig& config, std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!config.python.empty() && !fs::is_regular_file(config.python, ec)) {
        error = "Claude is not installed in this build: " + config.python.u8string() + " is missing.";
        return false;
    }
    if (!fs::is_regular_file(config.script, ec)) {
        error = "Claude is not installed in this build: " + config.script.u8string() + " is missing.";
        return false;
    }
    if (watchdog_.joinable()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (running_) {
                error = "Claude is already running.";
                return false;
            }
            stopping_ = true;
        }
        changed_.notify_all();
        watchdog_.join();
    }
    process_.wait();   // the previous run's worker
    unsigned generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_) {
            error = "Claude is already running.";
            return false;
        }
        if (!restartAllowedLocked()) {
            error = "Claude stopped unexpectedly " + std::to_string(kCrashLoopExits) +
                    " times within a minute; it is not restarted until you ask.";
            return false;
        }
        running_ = true;
        ready_ = false;
        turn_ = false;
        stopping_ = false;
        stderr_.clear();
        grace_ = config.shutdownGrace;
        generation = ++generation_;
    }

    build::ProcessOptions options;
    if (config.python.empty()) {
        options.args.push_back(config.script.u8string());
    } else {
        options.args = {config.python.u8string(), "-I", config.script.u8string()};
    }
    options.args.insert(options.args.end(), config.args.begin(), config.args.end());
    options.cwd = config.cwd;
    options.env = sidecarEnvironment(build::currentEnvironment(), config.apiKey);
    options.lowPriority = false;
    options.input = true;
    options.errorLines = [this](const std::string& line) { onErrorLine(line); };
    options.maxLineBytes = kMaxLineBytes;
    options.oversizeLine = [this](std::size_t bytes) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++protocolErrors_;
        }
        hostEvent("host.protocolError", ",\"text\":" + jsonQuote("a line of " + std::to_string(bytes) + " bytes was dropped"));
    };
    if (!process_.start(options, [this](const std::string& line) { onLine(line); }, [this](int code) { onExit(code); }, error)) {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
        return false;
    }
    watchdog_ = std::thread(&SidecarHost::watchReady, this, config.readyTimeout, generation);
    return true;
}

void SidecarHost::watchReady(std::chrono::milliseconds timeout, unsigned generation) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool settled = changed_.wait_for(lock, timeout, [&] { return ready_ || !running_ || stopping_ || generation_ != generation; });
    if (settled) {
        return;
    }
    lock.unlock();
    hostEvent("host.readyTimeout", ",\"timeoutMs\":" + std::to_string(timeout.count()));
    process_.kill();
}

void SidecarHost::shutdown() {
    bool wasRunning = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        wasRunning = running_;
        stopping_ = true;
    }
    changed_.notify_all();
    if (wasRunning) {
        write(Message("shutdown").line());
        process_.closeInput();
        std::unique_lock<std::mutex> lock(mutex_);
        if (!changed_.wait_for(lock, grace_, [&] { return !running_; })) {
            lock.unlock();
            process_.kill();
        }
    }
    process_.wait();   // no callback runs after this
    if (watchdog_.joinable()) {
        watchdog_.join();
    }
}

Refusal SidecarHost::prompt(const std::string& conversationId, const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (paid_) {
            return Refusal::PaidUsageDetected;
        }
        if (limit_) {
            return Refusal::LimitReached;
        }
        if (!running_) {
            return Refusal::NotRunning;
        }
        if (!ready_) {
            return Refusal::NotReady;
        }
        if (turn_) {
            return Refusal::TurnRunning;
        }
        turn_ = true;
    }
    const Refusal r = write(Message("prompt").str("conversationId", conversationId).str("text", text).line());
    if (r != Refusal::None) {
        std::lock_guard<std::mutex> lock(mutex_);
        turn_ = false;
    }
    return r;
}

Refusal SidecarHost::send(const Message& message) {
    // A prompt or limitCleared only through prompt() / clearLimit(), which apply the billing rules.
    if (message.type() == "prompt" || message.type() == "limitCleared") {
        return Refusal::NotThroughSend;
    }
    return write(message.line());
}

Refusal SidecarHost::clearLimit() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (paid_) {
            return Refusal::PaidUsageDetected;
        }
        limit_ = false;
        if (!running_) {
            return Refusal::None;
        }
    }
    return write(Message("limitCleared").line());
}

Refusal SidecarHost::write(const std::string& line) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) {
            return Refusal::NotRunning;
        }
    }
    if (!process_.write(line + "\n")) {
        hostEvent("host.protocolError", ",\"text\":\"writing to Claude failed\"");
        return Refusal::WriteFailed;
    }
    emit({"host.sent", line, nullptr});
    return Refusal::None;
}

void SidecarHost::onLine(const std::string& line) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) {
        return;
    }
    auto message = std::make_shared<mcp::JsonReply>();
    const bool parsed = !json5::from_string(line, message->doc());
    const json5::value type = parsed ? mcp::jget(message->doc(), "type") : json5::value();
    if (!parsed || !message->doc().is_object() || !type.is_string()) {
        int count = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            count = ++protocolErrors_;
        }
        const std::string excerpt = line.size() > 200 ? line.substr(0, 200) + "..." : line;
        hostEvent("host.protocolError", ",\"text\":\"not a protocol message\",\"count\":" + std::to_string(count) +
                                            ",\"line\":" + jsonQuote(excerpt));
        return;
    }
    const std::string kind = type.get_c_str();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (kind == "ready") {
            ready_ = true;
        } else if (kind == "limitReached" || kind == "paidOfferRefused") {
            limit_ = true;
        } else if (kind == "paidUsageDetected") {
            paid_ = true;
        } else if (kind == "turnFinished" || kind == "refused") {
            turn_ = false;
        }
    }
    changed_.notify_all();
    emit({kind, line, message});
    if (kind == "checkPath") {
        answerCheckPath(*message);
    }
}

void SidecarHost::setOpenFolder(const std::string& folder) {
    std::lock_guard<std::mutex> lock(mutex_);
    openFolder_ = folder;
}

void SidecarHost::answerCheckPath(const mcp::JsonReply& request) {
    std::string folderText;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        folderText = openFolder_;
    }
    const json5::value id = mcp::jget(request.doc(), "requestId");
    const json5::value list = mcp::jget(request.doc(), "paths");
    std::string answer = "{\"type\":\"pathCheck\",\"requestId\":" + jsonQuote(id.is_string() ? id.get_c_str() : "") + ",\"paths\":[";
    if (list.is_array()) {
        // The folder is checked like the paths: where it really leads, links read and never followed.
        const paths::CheckedPath folder = paths::CheckedPath::check(std::filesystem::u8path(folderText).wstring());
        std::size_t count = 0;
        for (const json5::value& item : json5::array_view(list)) {
            if (count++ == kMaxCheckedPaths) {
                break;
            }
            const std::string text = item.is_string() ? item.get_c_str() : "";
            const paths::CheckedPath path = paths::CheckedPath::check(std::filesystem::u8path(text).wstring());
            answer += std::string(count > 1 ? "," : "") + "{\"path\":" + jsonQuote(text) + ",\"kind\":" +
                      jsonQuote(paths::kindName(path.kind())) + ",\"local\":" + (path.isLocal() ? "true" : "false") +
                      ",\"underFolder\":" + (path.isLocal() && !folderText.empty() && paths::isUnder(path, folder) ? "true" : "false") + "}";
        }
    }
    answer += "],\"folder\":" + jsonQuote(folderText) + "}";
    if (write(answer) == Refusal::None) {
        emit({"host.sent", answer, nullptr});
    }
}

void SidecarHost::onErrorLine(const std::string& line) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stderr_.push_back(line);
        while (stderr_.size() > kStderrKept) {
            stderr_.pop_front();
        }
    }
    emit({"host.stderr", line, nullptr});
}

void SidecarHost::onExit(int code) {
    bool expected = false;
    std::string tail;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        expected = stopping_;
        running_ = false;
        ready_ = false;
        turn_ = false;
        if (!expected) {
            crashes_.push_back(std::chrono::steady_clock::now());
        }
        for (const std::string& l : stderr_) {
            tail += (tail.empty() ? "" : ",") + jsonQuote(l);
        }
    }
    changed_.notify_all();
    hostEvent("host.exited", ",\"code\":" + std::to_string(code) + ",\"expected\":" + (expected ? "true" : "false") +
                                 ",\"stderr\":[" + tail + "]");
}

void SidecarHost::hostEvent(const std::string& type, const std::string& jsonFields) {
    const std::string line = "{\"type\":" + jsonQuote(type) + jsonFields + "}";
    auto message = std::make_shared<mcp::JsonReply>();
    json5::from_string(line, message->doc());
    emit({type, line, message});
}

void SidecarHost::emit(const SidecarEvent& event) {
    if (handler_) {
        handler_(event);
    }
}

bool SidecarHost::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

bool SidecarHost::ready() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_;
}

bool SidecarHost::turnRunning() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return turn_;
}

bool SidecarHost::limitReached() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return limit_;
}

bool SidecarHost::paidUsageDetected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return paid_;
}

bool SidecarHost::restartAllowedLocked() const {
    const auto now = std::chrono::steady_clock::now();
    const auto recent = std::count_if(crashes_.begin(), crashes_.end(), [&](auto t) { return now - t < kCrashLoopWindow; });
    return recent < kCrashLoopExits;
}

bool SidecarHost::restartAllowed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return restartAllowedLocked();
}

void SidecarHost::allowRestart() {
    std::lock_guard<std::mutex> lock(mutex_);
    crashes_.clear();
}

int SidecarHost::protocolErrors() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return protocolErrors_;
}

} // namespace claudepanel
