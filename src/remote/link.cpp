#include "remote/link.h"

#include <stdexcept>
#include <utility>

namespace remote {

namespace {

constexpr std::size_t kLengths = 8;
constexpr double kMaxChannel = 4294967295.0;

// Not for a NaN either.
bool inRange(double value, double most) {
    return value >= 0 && value <= most;
}

void putLength(std::string& out, std::size_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        out += static_cast<char>((value >> shift) & 0xff);
    }
}

std::size_t lengthAt(const std::string& bytes, std::size_t at) {
    std::size_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::size_t>(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
    }
    return value;
}

// The JSON reader calls itself for each level.
bool tooDeep(const std::string& json) {
    std::size_t depth = 0;
    bool quoted = false;
    for (std::size_t i = 0; i < json.size(); ++i) {
        const char c = json[i];
        if (quoted) {
            if (c == '\\') {
                ++i;
            } else if (c == '"') {
                quoted = false;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == '{' || c == '[') {
            if (++depth > Link::kMaxDepth) {
                return true;
            }
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        } else if (c == '\'' || c == '/') {
            return true;   // JSON5's strings and comments: we don't write them, and they would fool this count
        }
    }
    return false;
}

} // namespace

Link::Link(Write write, OnMessage onMessage) : write_(std::move(write)), onMessage_(std::move(onMessage)) {
    channels_[0];
    writer_ = std::thread(&Link::writeAll, this);
}

Link::~Link() {
    close();
}

void Link::close() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    changed_.notify_all();
    if (writer_.joinable() && writer_.get_id() != std::this_thread::get_id()) {
        writer_.join();
    }
}

void Link::open(std::uint32_t channel) {
    std::lock_guard<std::mutex> lock(mutex_);
    channels_[channel];
}

void Link::queue(std::uint32_t number, Channel& channel, const std::string& type, const std::string& fields, const char* data, std::size_t size) {
    const std::string header = "{\"c\":" + std::to_string(number) + ",\"t\":" + mcp::jsonQuote(type) + ",\"f\":" + fields + "}";
    if (header.size() > kMaxHeader) {
        throw std::runtime_error("Link::queue: a message's header is too long");
    }
    std::string frame;
    frame.reserve(kLengths + header.size() + size);
    putLength(frame, header.size());
    putLength(frame, size);
    frame += header;
    frame.append(data, size);
    if (channel.waiting.empty()) {
        turns_.push_back(number);
    }
    channel.waiting.push_back(std::move(frame));
    changed_.notify_all();
}

bool Link::send(std::uint32_t channel, const std::string& type, const std::string& fields) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = channels_.find(channel);
    if (closed_ || it == channels_.end() || !it->second.open) {
        return false;
    }
    queue(channel, it->second, type, fields, "", 0);
    return true;
}

bool Link::sendData(std::uint32_t channel, const std::string& type, const char* data, std::size_t size, const std::string& fields) {
    std::unique_lock<std::mutex> lock(mutex_);
    while (size > 0) {
        auto it = channels_.end();
        changed_.wait(lock, [&]() {
            it = channels_.find(channel);
            return closed_ || it == channels_.end() || !it->second.open || it->second.underway < kWindow;
        });
        if (closed_ || it == channels_.end() || !it->second.open) {
            return false;
        }
        std::size_t piece = size < kMaxData ? size : kMaxData;
        const std::size_t room = kWindow - it->second.underway;
        piece = piece < room ? piece : room;
        it->second.underway += piece;
        queue(channel, it->second, type, fields, data, piece);
        data += piece;
        size -= piece;
    }
    return true;
}

void Link::consumed(std::uint32_t channel, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = channels_.find(channel);
    if (it == channels_.end() || !it->second.open || bytes == 0) {
        return;
    }
    if (bytes > it->second.received) {
        throw std::runtime_error("Link::consumed: more than what came");
    }
    it->second.received -= bytes;
    it->second.unsaid += bytes;
    if (it->second.unsaid >= kWindow / 4 && !closed_) {
        // On channel 0: before the data that may wait on its own.
        queue(0, channels_[0], "window", "{\"channel\":" + std::to_string(channel) + ",\"bytes\":" + std::to_string(it->second.unsaid) + "}", "", 0);
        it->second.unsaid = 0;
    }
}

void Link::finish(std::uint32_t channel) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = channels_.find(channel);
    if (it != channels_.end() && channel != 0) {
        it->second.open = false;
        if (it->second.waiting.empty()) {
            channels_.erase(it);
        }
    }
    changed_.notify_all();
}

void Link::writeAll() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this]() { return closed_ || !turns_.empty(); });
        if (closed_) {
            return;
        }
        const std::uint32_t number = turns_.front();
        turns_.pop_front();
        const auto it = channels_.find(number);
        const std::string frame = std::move(it->second.waiting.front());
        it->second.waiting.pop_front();
        if (!it->second.waiting.empty()) {
            turns_.push_back(number);
        } else if (!it->second.open) {
            channels_.erase(it);
        }
        lock.unlock();
        const bool written = write_(frame.data(), frame.size());
        lock.lock();
        if (!written) {
            closed_ = true;
            changed_.notify_all();
        }
    }
}

bool Link::take(Message& message, std::string& problem) {
    std::string header = pending_.substr(kLengths, lengthAt(pending_, 0));
    message.data = pending_.substr(kLengths + header.size(), lengthAt(pending_, 4));
    if (tooDeep(header) || json5::from_string(header, message.fields.doc()) || !message.fields.doc().is_object()) {
        problem = "a message that can't be read";
        return false;
    }
    const json5::value channel = mcp::jget(message.fields.doc(), "c");
    const double number = channel.is_number() ? channel.get<double>() : -1;
    message.type = mcp::jget(message.fields.doc(), "t").get_c_str("");
    if (!inRange(number, kMaxChannel) || message.type.empty()) {
        problem = "a message without its channel or type";
        return false;
    }
    message.channel = static_cast<std::uint32_t>(number);
    return true;
}

bool Link::feed(const char* data, std::size_t size, std::string& problem) {
    pending_.append(data, size);
    while (pending_.size() >= kLengths) {
        const std::size_t header = lengthAt(pending_, 0);
        const std::size_t body = lengthAt(pending_, 4);
        if (header > kMaxHeader || body > kMaxData) {
            problem = "a message that is too long";
            return false;
        }
        if (pending_.size() < kLengths + header + body) {
            return true;
        }
        Message message;
        if (!take(message, problem)) {
            return false;
        }
        pending_.erase(0, kLengths + header + body);
        if (message.channel == 0 && message.type == "window") {
            const json5::value channel = message.field("channel");
            const json5::value bytes = message.field("bytes");
            const double count = bytes.is_number() ? bytes.get<double>() : -1;
            const double number = channel.is_number() ? channel.get<double>() : -1;
            if (!inRange(count, static_cast<double>(kWindow)) || !inRange(number, kMaxChannel)) {
                problem = "a message that can't be read";
                return false;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = channels_.find(static_cast<std::uint32_t>(number));
            if (it != channels_.end()) {
                const std::size_t less = static_cast<std::size_t>(count);
                it->second.underway -= less < it->second.underway ? less : it->second.underway;
            }
            changed_.notify_all();
            continue;
        }
        if (!message.data.empty()) {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = channels_.find(message.channel);
            if (it == channels_.end() || !it->second.open) {
                continue;
            }
            it->second.received += message.data.size();
            if (it->second.received + it->second.unsaid > kWindow) {
                problem = "more data than was agreed";
                return false;
            }
        }
        const std::size_t bytes = message.data.size();
        const std::uint32_t channel = message.channel;
        if (onMessage_(message)) {
            consumed(channel, bytes);
        }
    }
    return true;
}

} // namespace remote
