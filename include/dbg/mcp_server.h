// McpServer: Model Context Protocol (JSON-RPC 2.0) front end over a DebugService.
// Transport is newline-delimited JSON, as MCP's stdio transport specifies.
#pragma once

#include "dbg/service.h"

#include <iosfwd>
#include <optional>

namespace dbg {

class McpServer {
public:
    explicit McpServer(DebugService& service) : service_(service) {}

    // One JSON-RPC message in, the response out (nullopt for notifications).
    std::optional<JsonReply> handle(const json5::value& request);

    // Reads messages from `in` until EOF, writing one response line per request to `out`.
    // (JSON-RPC batches are not supported: MCP dropped them in 2025-06-18.)
    void run(std::istream& in, std::ostream& out);

private:
    DebugService& service_;
};

} // namespace dbg
