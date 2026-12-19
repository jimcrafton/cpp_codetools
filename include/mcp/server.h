// mcp::Server: Model Context Protocol (JSON-RPC 2.0) over a ToolProvider. Transport-free: handle() takes
// one message; run() and the pipe transport (mcp/pipe.h) feed it newline-delimited JSON.
#pragma once

#include "mcp/json.h"

#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace mcp {

struct ParamInfo {
    std::string name;
    std::string type; // string | integer | boolean | number | array (of objects)
    std::string description;
};

struct ToolInfo {
    std::string name;
    std::string description;
    std::vector<ParamInfo> params;
    std::vector<std::string> required;
};

struct ResourceInfo {
    std::string uri;
    std::string name;
    std::string description;
    std::string mimeType;
};

// What a server offers. call() always returns an object: {"ok":true,...} or {"ok":false,"error":"..."}.
class ToolProvider {
public:
    virtual ~ToolProvider() = default;
    virtual std::vector<ToolInfo> tools() = 0;
    virtual JsonReply call(const std::string& name, const json5::value& args) = 0;
    virtual std::vector<ResourceInfo> resources() { return {}; }
    // The resource's text; nullopt for an unknown uri.
    virtual std::optional<std::string> readResource(const std::string& uri) {
        (void)uri;
        return std::nullopt;
    }
};

struct ServerInfo {
    std::string name;
    std::string version;
    std::string instructions;
};

class Server {
public:
    Server(ServerInfo info, ToolProvider& provider) : info_(std::move(info)), provider_(provider) {}

    // One JSON-RPC message in, the response out (nullopt for notifications).
    std::optional<JsonReply> handle(const json5::value& request);
    // One line of JSON text in, the response line out (no newline); nullopt when there is nothing to send.
    std::optional<std::string> handleLine(std::string line);
    // Reads lines from `in` until EOF, writing one response line per request to `out`.
    // (JSON-RPC batches are not supported: MCP dropped them in 2025-06-18.)
    void run(std::istream& in, std::ostream& out);

private:
    ServerInfo info_;
    ToolProvider& provider_;
};

} // namespace mcp
