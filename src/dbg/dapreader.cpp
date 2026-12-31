#include "dbg/dapreader.h"

namespace dbg {

namespace {

constexpr const char* kLength = "content-length:";

std::string lower(std::string text) {
    for (char& c : text) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return text;
}

} // namespace

std::string DapReader::framed(const std::string& json) {
    return "Content-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
}

bool DapReader::header(std::size_t end, std::string& problem) {
    bool found = false;
    for (std::size_t at = 0; at < end;) {
        std::size_t stop = pending_.find("\r\n", at);
        if (stop == std::string::npos || stop > end) {
            stop = end;
        }
        const std::string line = lower(pending_.substr(at, stop - at));
        at = stop + 2;
        if (line.rfind(kLength, 0) != 0) {
            continue;
        }
        std::size_t i = std::char_traits<char>::length(kLength);
        while (i < line.size() && line[i] == ' ') {
            ++i;
        }
        std::size_t value = 0;
        const std::size_t first = i;
        for (; i < line.size() && line[i] >= '0' && line[i] <= '9' && value <= kMaxMessage; ++i) {
            value = value * 10 + static_cast<std::size_t>(line[i] - '0');
        }
        if (found || i == first || i != line.size() || value > kMaxMessage) {
            problem = value > kMaxMessage ? "the debugger sent a message that is too large" : "the debugger sent something that isn't a message";
            return false;
        }
        body_ = value;
        found = true;
    }
    if (!found) {
        problem = "the debugger sent something that isn't a message";
    }
    return found;
}

bool DapReader::feed(const char* data, std::size_t size, const std::function<void(Message message)>& onMessage, std::string& problem) {
    pending_.append(data, size);
    for (;;) {
        if (!inBody_) {
            const std::size_t end = pending_.find("\r\n\r\n");
            if (end == std::string::npos ? pending_.size() > kMaxHeader : end > kMaxHeader) {
                problem = "the debugger sent something that isn't a message";
                return false;
            }
            if (end == std::string::npos) {
                return true;
            }
            if (!header(end, problem)) {
                return false;
            }
            pending_.erase(0, end + 4);
            inBody_ = true;
        }
        if (pending_.size() < body_) {
            return true;
        }
        const std::string json = pending_.substr(0, body_);
        pending_.erase(0, body_);
        inBody_ = false;
        const auto message = std::make_shared<mcp::JsonReply>();
        if (mcp::tooDeep(json, kMaxDepth) || json5::from_string(json, message->doc()) || !message->doc().is_object()) {
            problem = "the debugger sent a message that can't be read";
            return false;
        }
        onMessage(message);
    }
}

} // namespace dbg
