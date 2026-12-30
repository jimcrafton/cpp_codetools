// The messages between codetools and its agent on a host (docs/remote-host-plan.md), over one pair of pipes. Both sides use this class.
// A message is: header length, data length (32 bits each, low byte first), a JSON header {"c":channel,"t":type,"f":{fields}}, the data.
// Each job has its own channel. Small pieces, channels in turn, and at most kWindow bytes under way per channel: a large push doesn't hold up
// the others, and a side that is slow is waited for instead of buffered for.
#pragma once

#include <mcp/json.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace remote {

struct Message {
    std::uint32_t channel = 0;   // 0: the connection itself
    std::string type;
    mcp::JsonReply fields;       // {"f":{...}}: read with field()
    std::string data;

    json5::value field(const char* name) const { return mcp::jget(mcp::jget(fields.doc(), "f"), name); }
    std::string text(const char* name) const { return field(name).get_c_str(""); }
};

class Link {
public:
    static constexpr const char* kMarker = "codetools-agent-1";   // the agent's first line; the number is the messages' version
    static constexpr std::size_t kMaxHeader = 64u * 1024u;
    static constexpr std::size_t kMaxData = 32u * 1024u;
    static constexpr std::size_t kMaxDepth = 16;                  // of a header's JSON
    static constexpr std::size_t kWindow = 512u * 1024u;

    // All of the bytes, or false when the other side is gone. May block.
    using Write = std::function<bool(const char* data, std::size_t size)>;
    // On feed()'s thread; it must not block. True: it is done with the message's data; false: consumed() follows.
    using OnMessage = std::function<bool(Message& message)>;

    Link(Write write, OnMessage onMessage);
    ~Link();   // close()
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // Bytes from the other side. False, with `problem`: they make no sense, and the connection is of no use any more.
    bool feed(const char* data, std::size_t size, std::string& problem);

    // Before a channel's first message, on both sides.
    void open(std::uint32_t channel);
    // fields: a JSON object. Never blocks. False: closed, or no such channel.
    bool send(std::uint32_t channel, const std::string& type, const std::string& fields = "{}");
    // In pieces, waiting while the other side has enough. False: the channel or the link was closed meanwhile.
    bool sendData(std::uint32_t channel, const std::string& type, const char* data, std::size_t size, const std::string& fields = "{}");
    void consumed(std::uint32_t channel, std::size_t bytes);
    // Nothing more is sent on it, except what already waits; what comes for it is dropped.
    void finish(std::uint32_t channel);
    // Ends the sending. Whoever makes write() block must have ended that first.
    void close();

private:
    struct Channel {
        bool open = true;
        std::deque<std::string> waiting;
        std::size_t underway = 0;    // data sent and not consumed there
        std::size_t received = 0;    // data that came and isn't consumed here
        std::size_t unsaid = 0;      // consumed here, and not told yet
    };

    void queue(std::uint32_t number, Channel& channel, const std::string& type, const std::string& fields, const char* data, std::size_t size);   // locked
    void writeAll();
    bool take(Message& message, std::string& problem);

    Write write_;
    OnMessage onMessage_;
    std::string pending_;   // feed()'s
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::uint32_t, Channel> channels_;
    std::deque<std::uint32_t> turns_;   // the channels with something waiting
    bool closed_ = false;
    std::thread writer_;
};

} // namespace remote
