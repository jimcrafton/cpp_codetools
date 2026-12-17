// An MCP client for the GUI tests: what a real client (Claude Code's codetools_mcp bridge) sends on the IDE's pipe.
#pragma once

#include <mcp/json.h>
#include <mcp/pipe.h>

#include <stdexcept>
#include <string>

namespace guitest
{
    // An MCP client on the test IDE's pipe: one call at a time, from any one thread.
    class McpClient {
    public:
        explicit McpClient(const std::string& pipe) {
            const std::wstring name(pipe.begin(), pipe.end());
            if (!pipe_.connect(name, 20000)) {
                throw std::runtime_error("cannot connect to " + pipe + ": " + pipe_.error());
            }
            request("initialize", R"({"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"guitest","version":"1"}})");
        }

        // A tool's result object ({"ok":...}), as the tool wrote it.
        mcp::JsonReply call(const std::string& tool, const std::string& argsJson = "{}") {
            mcp::JsonReply reply = request("tools/call", R"({"name":")" + tool + R"(","arguments":)" + argsJson + "}");
            mcp::JsonReply result;
            json5::from_string(reply["result"]["content"][0]["text"].get_c_str(), result.doc());
            return result;
        }

        // The names tools/list gives, as one ",a,b,c," string.
        std::string toolNames() {
            mcp::JsonReply reply = request("tools/list", "{}");
            std::string names = ",";
            const json5::value tools = reply["result"]["tools"];
            for (std::size_t i = 0; i < json5::array_view(tools).size(); ++i) {
                names += std::string(tools[i]["name"].get_c_str()) + ",";
            }
            return names;
        }

    private:
        mcp::JsonReply request(const std::string& method, const std::string& paramsJson) {
            const std::string line = R"({"jsonrpc":"2.0","id":)" + std::to_string(++id_) + R"(,"method":")" + method + R"(","params":)" + paramsJson + "}\n";
            if (!pipe_.write(line.data(), line.size())) {
                throw std::runtime_error("the IDE closed the pipe");
            }
            while (pending_.find('\n') == std::string::npos) {
                char buffer[4096];
                std::size_t got = 0;
                if (!pipe_.read(buffer, sizeof(buffer), got)) {
                    throw std::runtime_error("the IDE closed the pipe");
                }
                pending_.append(buffer, got);
            }
            const std::size_t newline = pending_.find('\n');
            mcp::JsonReply reply;
            json5::from_string(pending_.substr(0, newline), reply.doc());
            pending_.erase(0, newline + 1);
            return reply;
        }

        mcp::PipeClient pipe_;
        std::string pending_;
        int id_ = 0;
    };
}
