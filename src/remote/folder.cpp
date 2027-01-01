#include "remote/folder.h"

#include "remote/sha256.h"

#include <condition_variable>
#include <deque>
#include <stdexcept>
#include <utility>

namespace remote {

namespace {

constexpr std::size_t kMaxListed = 200000;
constexpr std::size_t kMaxText = 500;   // of what the host says in its own words
constexpr const char* kNonsense = "the helper program on the host sent something that can't be read";

// From the host: for the user's eyes only.
std::string shown(const std::string& text) {
    std::string out;
    for (const char c : text.substr(0, kMaxText)) {
        out += static_cast<unsigned char>(c) < ' ' || c == 0x7f ? '?' : c;
    }
    return out;
}

// Before it goes into a message, which has a limit.
bool refused(const std::string& path, HostFolder::Change& change) {
    if (safeInFolder(path)) {
        return false;
    }
    change.error = shown(path) + " is no file of the project";
    return true;
}

} // namespace

// What the job says, for the thread that waits. Shared with the agent's thread, which may still speak when the HostFolder is gone.
struct HostFolder::State {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Message> waiting;
    bool ended = false;
    bool cancelled = false;   // nobody reads any more
    std::string error;
    std::string real;
    std::string failure;      // why nothing more is asked

    // False: it has ended, or was cancelled.
    bool next(Message& message) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [this]() { return cancelled || ended || !waiting.empty(); });
        if (cancelled || waiting.empty()) {
            return false;
        }
        message = std::move(waiting.front());
        waiting.pop_front();
        return true;
    }
};

Browsed browse(Agent& agent, const std::string& path) {
    struct Answer {
        std::mutex mutex;
        std::condition_variable changed;
        std::string names;
        Browsed result;
        bool ended = false;
    };
    const auto answer = std::make_shared<Answer>();
    const std::uint32_t job = agent.open("browse", "{\"path\":" + mcp::jsonQuote(path) + "}", [answer](Message& message) {
        constexpr std::size_t kMaxNames = 8u << 20;
        std::lock_guard<std::mutex> lock(answer->mutex);
        if (message.type == "data" && answer->names.size() < kMaxNames) {
            answer->names += message.data;
        } else if (message.type == "end") {
            answer->result.error = shown(message.text("error"));
            answer->result.path = message.text("path");
            answer->result.refusal = shown(message.text("refusal"));
            answer->result.more = message.field("more").get_bool(false);
            answer->ended = true;
            answer->changed.notify_all();
        }
        return true;
    });
    Browsed result;
    if (job == 0) {
        result.error = "not connected";
        return result;
    }
    std::unique_lock<std::mutex> lock(answer->mutex);
    answer->changed.wait(lock, [&answer]() { return answer->ended; });
    result = std::move(answer->result);
    for (std::size_t at = 0, end = 0; (end = answer->names.find('\0', at)) != std::string::npos; at = end + 1) {
        const std::string name = answer->names.substr(at, end - at);
        if (safeRelative(name) && name.find('/') == std::string::npos) {
            result.folders.push_back(name);
        }
    }
    if (result.error.empty() && (result.path.empty() || result.path[0] != '/')) {
        result.error = kNonsense;
    }
    return result;
}

HostFolder::HostFolder(Agent& agent) : agent_(agent), state_(std::make_shared<State>()) {}

HostFolder::~HostFolder() {
    cancel();
}

bool HostFolder::open(const std::string& path, std::string& error, std::string& real) {
    std::lock_guard<std::mutex> one(one_);
    if (job_ != 0) {
        throw std::runtime_error("HostFolder::open: it is open already");
    }
    const std::uint32_t job = agent_.open("folder", "{\"path\":" + mcp::jsonQuote(path) + "}", [state = state_](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        bool taken = true;
        if (message.type == "end") {
            state->error = shown(message.text("error"));
            state->real = message.text("real");
            state->ended = true;
        } else if (!state->cancelled) {
            taken = message.data.empty();
            state->waiting.push_back(std::move(message));
        }
        state->changed.notify_all();
        return taken;
    });
    if (job == 0) {
        error = "not connected";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        job_ = job;
        if (state_->cancelled) {
            agent_.cancel(job_);
        }
    }
    Message message;
    if (state_->next(message) && message.type == "opened") {
        return true;
    }
    if (!message.type.empty()) {
        fail(kNonsense);
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    error = !state_->failure.empty() ? state_->failure : state_->cancelled ? "stopped" : state_->error;
    real = state_->real;
    return false;
}

void HostFolder::cancel() {
    std::size_t left = 0;
    std::uint32_t job = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->cancelled) {
            return;
        }
        state_->cancelled = true;
        job = state_->ended ? 0 : job_;
        for (const Message& message : state_->waiting) {
            left += message.data.size();
        }
        state_->waiting.clear();
    }
    state_->changed.notify_all();
    if (job != 0) {
        agent_.consumed(job, left);   // it may wait for that before it hears of the end
        agent_.cancel(job);
    }
}

void HostFolder::fail(const std::string& problem) {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->failure = state_->failure.empty() ? problem : state_->failure;
    }
    cancel();
}

bool HostFolder::answer(const std::function<bool(const std::string& data)>& onData, mcp::JsonReply& fields, std::string& error) {
    Message message;
    while (state_->next(message)) {
        if (message.type == "data" && onData && onData(message.data)) {
            agent_.consumed(job_, message.data.size());
            continue;
        }
        if (message.type == "result") {
            fields = std::move(message.fields);
            return true;
        }
        const std::size_t size = message.data.size();
        agent_.consumed(job_, size);
        fail(kNonsense);
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    error = !state_->failure.empty() ? state_->failure : state_->cancelled ? "stopped" : !state_->error.empty() ? state_->error : "the folder isn't open";
    return false;
}

HostFolder::List HostFolder::list() {
    std::lock_guard<std::mutex> one(one_);
    List list;
    std::string text;
    mcp::JsonReply fields;
    agent_.send(job_, "list");
    const bool answered = answer([&](const std::string& data) {
        text += data;
        std::size_t at = 0;
        while (text.find('\0', at) != std::string::npos) {
            Listed file;
            if (!Listed::read(text, at, file) || list.files.size() > kMaxListed) {
                return false;
            }
            list.files.push_back(std::move(file));
        }
        text.erase(0, at);
        return text.size() < 2 * kMaxPathBytes;
    }, fields, list.error);
    if (answered) {
        const json5::value result = mcp::jget(fields.doc(), "f");
        list.error = shown(mcp::jget(result, "error").get_c_str(""));
        list.note = shown(mcp::jget(result, "note").get_c_str(""));
        list.git = mcp::jget(result, "git").get_bool(false);
    }
    if (!list.error.empty()) {
        list.files.clear();
    }
    return list;
}

bool HostFolder::read(const std::vector<std::string>& paths, std::size_t maxSize, const OnFile& onFile, std::string& error) {
    std::lock_guard<std::mutex> one(one_);
    std::string names;
    for (const std::string& path : paths) {
        names += path;
        names += '\0';
    }
    maxSize = maxSize < kMaxFile ? maxSize : kMaxFile;
    if (!agent_.send(job_, "read", "{\"size\":" + std::to_string(names.size()) + ",\"limit\":" + std::to_string(maxSize) + "}")) {
        error = "not connected";
        return false;
    }
    if (!names.empty()) {
        agent_.write(job_, names);
    }
    std::string text;
    Fetched header;
    bool inside = false;   // a file: its header is read
    std::size_t next = 0;
    mcp::JsonReply fields;
    const bool answered = answer([&](const std::string& data) {
        text += data;
        std::size_t at = 0;
        for (;;) {
            if (!inside) {
                const std::size_t end = text.find('\0', at);
                if (end == std::string::npos) {
                    break;
                }
                if (end - at > Fetched::kMaxText || !Fetched::read(text, at, header) || header.at != next || next >= paths.size() || header.size > maxSize) {
                    return false;
                }
                ++next;
                inside = true;
            }
            if (text.size() - at < header.size) {
                break;
            }
            std::string bytes = text.substr(at, header.size);
            at += header.size;
            inside = false;
            if (header.error.empty() && Sha256::of(bytes) != header.sum) {
                return false;
            }
            header.error = shown(header.error);
            onFile(header, bytes);
        }
        text.erase(0, at);
        return inside || text.size() <= Fetched::kMaxText;
    }, fields, error);
    if (answered && next != paths.size()) {
        error = kNonsense;
    }
    return answered && next == paths.size();
}

bool HostFolder::ignored(const std::vector<std::string>& paths, std::vector<std::string>& found, bool& git, std::string& error) {
    std::lock_guard<std::mutex> one(one_);
    std::string names;
    for (const std::string& path : paths) {
        names += path;
        names += '\0';
    }
    if (!agent_.send(job_, "ignored", "{\"size\":" + std::to_string(names.size()) + "}")) {
        error = "not connected";
        return false;
    }
    if (!names.empty()) {
        agent_.write(job_, names);
    }
    std::string text;
    mcp::JsonReply fields;
    if (!answer([&](const std::string& data) {
            text += data;
            return text.size() <= names.size();
        }, fields, error)) {
        return false;
    }
    git = mcp::jget(mcp::jget(fields.doc(), "f"), "git").get_bool(false);
    for (std::size_t at = 0, end = 0; (end = text.find('\0', at)) != std::string::npos; at = end + 1) {
        found.push_back(text.substr(at, end - at));
    }
    return true;
}

bool HostFolder::ended() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->ended || state_->cancelled;
}

HostFolder::Change HostFolder::change(const std::string& type, const std::string& fields, const std::string& bytes) {
    std::lock_guard<std::mutex> one(one_);
    Change change;
    if (!agent_.send(job_, type, fields) || (!bytes.empty() && !agent_.write(job_, bytes))) {
        // Its "end" says why.
        std::lock_guard<std::mutex> lock(state_->mutex);
        change.error = !state_->failure.empty() ? state_->failure : state_->cancelled ? "stopped" : !state_->error.empty() ? state_->error : "not connected";
        return change;
    }
    mcp::JsonReply reply;
    if (!answer({}, reply, change.error)) {
        return change;
    }
    const json5::value result = mcp::jget(reply.doc(), "f");
    const auto text = [&result](const char* name) { return std::string(mcp::jget(result, name).get_c_str("")); };
    change.sum = text("sum");
    change.stamp = text("stamp");
    if (mcp::jget(result, "ok").get_bool(false)) {
        change.is = Change::Is::Done;
    } else if (mcp::jget(result, "conflict").get_bool(false)) {
        change.is = Change::Is::Conflict;
        change.other = mcp::jget(result, "other").get_bool(false);
    } else {
        change.error = shown(text("error"));
        change.error = change.error.empty() ? kNonsense : change.error;
    }
    return change;
}

HostFolder::Change HostFolder::write(const std::string& path, const std::string& old, const std::string& bytes, bool executable) {
    Change bad;
    if (refused(path, bad)) {
        return bad;
    }
    if (bytes.size() > kMaxFile) {
        bad.error = path + " is too large";
        return bad;
    }
    return change("write", "{\"path\":" + mcp::jsonQuote(path) + ",\"old\":" + mcp::jsonQuote(old) + ",\"size\":" + std::to_string(bytes.size()) +
                               ",\"executable\":" + (executable ? "true" : "false") + "}", bytes);
}

HostFolder::Change HostFolder::remove(const std::string& path, const std::string& old) {
    Change bad;
    if (refused(path, bad)) {
        return bad;
    }
    return change("delete", "{\"path\":" + mcp::jsonQuote(path) + ",\"old\":" + mcp::jsonQuote(old) + "}", {});
}

HostFolder::Change HostFolder::rename(const std::string& from, const std::string& to, const std::string& old) {
    Change bad;
    if (refused(from, bad) || refused(to, bad)) {
        return bad;
    }
    return change("rename", "{\"path\":" + mcp::jsonQuote(from) + ",\"to\":" + mcp::jsonQuote(to) + ",\"old\":" + mcp::jsonQuote(old) + "}", {});
}

HostFolder::Change HostFolder::removeFolder(const std::string& path) {
    Change bad;
    if (refused(path, bad)) {
        return bad;
    }
    return change("remove-folder", "{\"path\":" + mcp::jsonQuote(path) + "}", {});
}

struct HostWatch::State {
    std::mutex mutex;   // held while an event is called
    std::condition_variable changed;
    Events events;
    std::string text;
    std::vector<Listed> files;
    std::string error;
    bool watching = false;
    bool ended = false;   // or what came makes no sense, or nobody listens any more
};

HostWatch::HostWatch(Agent& agent) : agent_(agent), state_(std::make_shared<State>()) {}

HostWatch::~HostWatch() {
    bool ended = false;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        ended = state_->ended;
        state_->ended = true;
    }
    if (job_ != 0 && (!ended || state_->error == kNonsense)) {
        agent_.cancel(job_);
    }
}

bool HostWatch::start(const std::string& path, Events events, std::string& error) {
    if (job_ != 0) {
        throw std::runtime_error("HostWatch::start: it is started already");
    }
    state_->events = std::move(events);
    job_ = agent_.open("watch", "{\"path\":" + mcp::jsonQuote(path) + "}", [state = state_](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->ended) {
            return true;
        }
        const auto end = [&state](const std::string& why) {
            state->ended = true;
            state->error = why;
            state->files.clear();
            if (state->watching) {
                state->events.ended(why);
            }
            state->changed.notify_all();
        };
        if (message.type == "end") {
            end(shown(message.text("error")));
        } else if (message.type == "watching" || message.type == "changed") {
            const std::string reason = shown(message.text("polling"));
            state->watching = true;
            state->changed.notify_all();
            if (!reason.empty()) {
                state->events.polling(reason);
            }
            if (!state->text.empty()) {
                end(kNonsense);
            } else if (!state->files.empty()) {
                state->events.changed(std::move(state->files));
                state->files.clear();
            }
        } else if (message.type == "data") {
            state->text += message.data;
            std::size_t at = 0;
            while (state->text.find('\0', at) != std::string::npos) {
                Listed file;
                if (!Listed::read(state->text, at, file) || state->files.size() > kMaxListed) {
                    end(kNonsense);
                    return true;
                }
                state->files.push_back(std::move(file));
            }
            state->text.erase(0, at);
            if (state->text.size() > 2 * kMaxPathBytes) {
                end(kNonsense);
            }
        }
        return true;
    });
    if (job_ == 0) {
        error = "not connected";
        return false;
    }
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->changed.wait(lock, [this]() { return state_->watching || state_->ended; });
    error = state_->watching ? std::string() : state_->error.empty() ? "stopped" : state_->error;
    return state_->watching;
}

} // namespace remote
