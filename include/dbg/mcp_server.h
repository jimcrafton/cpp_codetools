// McpServer: the debugger's MCP front end - DebugService's commands as mcp::Server tools.
#pragma once

#include "dbg/service.h"
#include "mcp/server.h"

#include <iosfwd>
#include <optional>

namespace dbg {

// DebugService as an MCP tool provider (tools by policy; the snapshot and console as resources).
class DebugToolProvider : public mcp::ToolProvider {
public:
    explicit DebugToolProvider(DebugService& service) : service_(service) {}

    std::vector<mcp::ToolInfo> tools() override;
    JsonReply call(const std::string& name, const json5::value& args) override;
    std::vector<mcp::ResourceInfo> resources() override;
    std::optional<std::string> readResource(const std::string& uri) override;

    static mcp::ServerInfo serverInfo();

private:
    DebugService& service_;
};

class McpServer {
public:
    explicit McpServer(DebugService& service) : provider_(service), server_(DebugToolProvider::serverInfo(), provider_) {}

    std::optional<JsonReply> handle(const json5::value& request) { return server_.handle(request); }
    void run(std::istream& in, std::ostream& out) { server_.run(in, out); }

private:
    DebugToolProvider provider_;
    mcp::Server server_;
};

} // namespace dbg
