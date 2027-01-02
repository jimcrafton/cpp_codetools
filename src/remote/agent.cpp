#include "remote/agent.h"

#include "remote/sha256.h"

#include <chrono>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace remote {

namespace {

constexpr const char* kHere = "codetools-program-here";
constexpr const char* kMissing = "codetools-program-missing";
constexpr const char* kFailed = "codetools-program-failed";
constexpr std::size_t kKeptErrors = 200;
constexpr std::size_t kMaxErrorLine = 4096;

} // namespace

std::string Agent::script() {
    // `read` takes one character at a time from a pipe: what comes after its line stays for whoever is next.
    // The program is read with dd, each time no more than what is left: macOS's `head -c` also takes what comes after it.
    // Temporary name, then renamed: a half program never gets the name. In a subshell for umask and exit.
    return probeScript() + R"sh(
while read -r verb id size; do
    d="$HOME/.codetools/agent/$id"; f="$d/codetools_agent"; new="$d/new.$$"
    case "$verb" in
    have)
        if [ -x "$f" ]; then echo codetools-program-here; else echo codetools-program-missing; fi;;
    install)
        if ( umask 077 && mkdir -p "$d" && : > "$new" || exit 1
            have=0
            while [ "$have" -lt "$size" ]; do
                dd bs="$((size - have))" count=1 2>/dev/null >> "$new" || exit 1
                now=$(wc -c < "$new" | tr -d ' ')
                [ "$now" -gt "$have" ] || exit 1
                have=$now
            done
            chmod 700 "$new" && mv -f "$new" "$f" )
        then echo codetools-program-here; else rm -f "$new"; echo codetools-program-failed; fi;;
    start)
        exec "$f" --stdio;;
    esac
done
)sh";
}

std::string Agent::programName(const HostInfo& host) {
    // The host says it, and it becomes a file name here.
    std::string machine = host.machine;
    if (host.system == "Linux" && machine == "arm64") {
        machine = "aarch64";
    }
    if (machine.empty() || machine.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
        return {};
    }
    return host.system == "Linux" ? "codetools_agent-linux-" + machine : host.system == "Darwin" ? "codetools_agent-macos-" + machine : std::string();
}

Agent::~Agent() {
    stop();
}

bool Agent::start(const Options& options, Events events, std::string& error) {
    if (phase_ != Phase::Idle) {
        throw std::runtime_error("Agent::start: it was started already");
    }
    options_ = options;
    events_ = std::move(events);
    phase_ = Phase::Probing;
    build::ProcessOptions process;
    process.args = options_.args;
    process.env = options_.env;
    process.lowPriority = false;
    process.input = true;
    process.maxLineBytes = kMaxErrorLine;
    process.rawOutput = [this](const char* data, std::size_t size) { receive(data, size); };
    process.errorLines = [this](const std::string& text) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (errorLines_.size() == kKeptErrors) {
                errorLines_.erase(errorLines_.begin());
            }
            errorLines_.push_back(text);
        }
        if (events_.errorLine) {
            events_.errorLine(text);
        }
    };
    if (!process_.start(process, {}, [this](int exitCode) { ended(exitCode); }, error)) {
        phase_ = Phase::Idle;
        return false;
    }
    worker_ = std::thread(&Agent::work, this);
    return true;
}

void Agent::proceed() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        proceed_ = true;
    }
    changed_.notify_all();
}

bool Agent::ready() {
    std::lock_guard<std::mutex> lock(mutex_);
    return phase_ == Phase::Ready;
}

void Agent::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    process_.kill();   // a write that waits lets go
    process_.wait();
    if (worker_.joinable()) {
        worker_.join();
    }
    if (link_ != nullptr) {
        link_->close();
    }
}

void Agent::fail(const std::string& problem) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (problem_.empty()) {
            problem_ = problem;
        }
    }
    process_.kill();
}

void Agent::receive(const char* data, std::size_t size) {
    if (link_ == nullptr) {
        greeting_.append(data, size);
        greeted_ += size;
        for (std::size_t end = greeting_.find('\n'); link_ == nullptr && end != std::string::npos; end = greeting_.find('\n')) {
            std::string text = greeting_.substr(0, end);
            greeting_.erase(0, end + 1);
            if (!text.empty() && text.back() == '\r') {
                text.pop_back();
            }
            line(text);
        }
        if (link_ == nullptr) {
            if (greeted_ > kMaxGreeting) {
                fail("the host printed too much before it answered");
            }
            return;
        }
        std::string rest;
        rest.swap(greeting_);
        if (!rest.empty()) {
            receive(rest.data(), rest.size());
        }
        return;
    }
    std::string problem;
    if (!link_->feed(data, size, problem)) {
        fail("the helper program on the host sent " + problem);
    }
}

void Agent::line(const std::string& text) {
    Phase phase;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        phase = phase_;
    }
    if (phase == Phase::Probing && id_.empty()) {
        lines_.push_back(text);
        const std::optional<HostInfo> info = readProbe(lines_);
        if (!info) {
            return;
        }
        host_ = *info;
        lines_.clear();
        if (loadProgram()) {
            process_.write("have " + id_ + "\n");
        }
    } else if (phase == Phase::Probing && (text == kHere || text == kMissing)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            missing_ = text == kMissing;
            phase_ = Phase::Probed;
        }
        if (events_.probed) {
            events_.probed(host_, text == kMissing);
        }
    } else if (phase == Phase::Starting && text == kFailed) {
        fail("the helper program could not be put in ~/.codetools/agent on the host");
    } else if (phase == Phase::Starting && text == kHere) {
        process_.write("start " + id_ + "\n");
    } else if (phase == Phase::Starting && text == Link::kMarker) {
        link_ = std::make_unique<Link>([this](const char* data, std::size_t size) { return process_.write(std::string(data, size)); },
                                       [this](Message& message) { return this->message(message); });
        if (!options_.toolFolders.empty()) {   // before any job
            std::string folders;
            for (const std::string& folder : options_.toolFolders) {
                folders += (folders.empty() ? "" : ",") + mcp::jsonQuote(folder);
            }
            link_->send(0, "path", "{\"folders\":[" + folders + "]}");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            phase_ = Phase::Ready;
        }
        changed_.notify_all();
        if (events_.ready) {
            events_.ready();
        }
    }
}

bool Agent::loadProgram() {
    const std::string name = programName(host_);
    std::ifstream file;
    if (!name.empty()) {
        file.open(options_.programs / name, std::ios::binary);
    }
    if (!file) {
        fail("this codetools has no helper program for " + host_.system + " " + host_.machine);
        return false;
    }
    program_.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    if (program_.empty() || program_.size() > kMaxProgram) {
        fail("the helper program " + name + " is damaged");
        return false;
    }
    id_ = Sha256::of(program_).substr(0, 32);
    return true;
}

void Agent::work() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this]() { return stopping_ || (proceed_ && phase_ == Phase::Probed); });
    if (stopping_) {
        return;
    }
    phase_ = Phase::Starting;
    const bool missing = missing_;
    lock.unlock();
    if (missing) {
        process_.write("install " + id_ + " " + std::to_string(program_.size()) + "\n");
        process_.write(program_);   // line() starts it once it is there
    } else {
        process_.write("start " + id_ + "\n");
    }
    program_ = std::string();
    lock.lock();
    while (!changed_.wait_for(lock, std::chrono::seconds(kPingSeconds), [this]() { return stopping_; })) {
        if (phase_ == Phase::Ready) {
            link_->send(0, "ping");
        }
    }
}

void Agent::ended(int exitCode) {
    std::map<std::uint32_t, OnMessage> jobs;
    std::string problem;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool ready = phase_ == Phase::Ready;
        problem = stopping_ ? std::string() : !problem_.empty() ? problem_ : ready ? "the connection was lost" : connectProblem(errorLines_, exitCode);
        stopping_ = true;
        jobs.swap(jobs_);
    }
    changed_.notify_all();
    for (auto& [job, onMessage] : jobs) {
        Message last;
        last.channel = job;
        last.type = "end";
        const std::string fields = "{\"f\":{\"error\":\"the connection was lost\"}}";
        if (json5::from_string(fields, last.fields.doc())) {
            throw std::runtime_error("Agent::ended: its own message can't be read");
        }
        onMessage(last);
    }
    if (events_.closed) {
        events_.closed(problem);
    }
}

bool Agent::message(Message& message) {
    if (message.channel == 0) {
        return true;
    }
    OnMessage onMessage;
    const bool last = message.type == "end";
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = jobs_.find(message.channel);
        if (it == jobs_.end()) {
            return true;
        }
        onMessage = it->second;
        if (last) {
            jobs_.erase(it);
        }
    }
    const std::uint32_t job = message.channel;
    const bool consumed = onMessage(message);
    if (last) {
        link_->finish(job);
        return false;
    }
    return consumed;
}

std::uint32_t Agent::open(const std::string& type, const std::string& fields, OnMessage onMessage) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (phase_ != Phase::Ready || stopping_) {
        return 0;
    }
    const std::uint32_t job = ++lastJob_;
    jobs_[job] = std::move(onMessage);
    link_->open(job);
    link_->send(job, type, fields);
    return job;
}

bool Agent::send(std::uint32_t job, const std::string& type, const std::string& fields) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ != Phase::Ready || stopping_) {
            return false;
        }
    }
    return link_->send(job, type, fields);
}

bool Agent::write(std::uint32_t job, const std::string& data) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (phase_ != Phase::Ready || stopping_) {
            return false;
        }
    }
    return link_->sendData(job, "data", data.data(), data.size());
}

void Agent::consumed(std::uint32_t job, std::size_t bytes) {
    link_->consumed(job, bytes);
}

void Agent::cancel(std::uint32_t job) {
    send(job, "kill");
}

} // namespace remote
