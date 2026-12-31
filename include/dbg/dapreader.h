// DAP's messages on a pipe: "Content-Length: n", an empty line, n bytes of JSON.
#pragma once

#include <mcp/json.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace dbg {

// Bytes in, messages out. The other side may be on another computer: what makes no sense or is too large ends it.
class DapReader {
public:
    static constexpr std::size_t kMaxHeader = 4u * 1024u;
    static constexpr std::size_t kMaxMessage = 32u * 1024u * 1024u;
    static constexpr std::size_t kMaxDepth = 64;

    using Message = std::shared_ptr<const mcp::JsonReply>;   // an object

    // Calls onMessage for each whole message. False, with `problem`: the pipe is of no use any more.
    bool feed(const char* data, std::size_t size, const std::function<void(Message message)>& onMessage, std::string& problem);

    static std::string framed(const std::string& json);

private:
    bool header(std::size_t end, std::string& problem);

    std::string pending_;
    std::size_t body_ = 0;       // of the message under way
    bool inBody_ = false;
};

} // namespace dbg
