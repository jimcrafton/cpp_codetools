// cppdebug_mcp: stdio MCP server hosting its own headless DebugSession.
//   cppdebug_mcp [--policy=read-only|standard|full] [--allow-dir=<folder>]...
// Launch is restricted to --allow-dir folders (default: the working directory).
#include "dbg/mcp_server.h"

#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    dbg::PolicyLevel policy = dbg::PolicyLevel::Standard;
    std::vector<std::filesystem::path> roots;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--policy=read-only") {
            policy = dbg::PolicyLevel::ReadOnly;
        } else if (a == "--policy=standard") {
            policy = dbg::PolicyLevel::Standard;
        } else if (a == "--policy=full") {
            policy = dbg::PolicyLevel::Full;
        } else if (a.rfind("--allow-dir=", 0) == 0) {
            roots.push_back(std::filesystem::u8path(a.substr(12)));
        } else {
            std::cerr << "cppdebug_mcp: unknown argument " << a << "\n";
            return 2;
        }
    }
    if (roots.empty()) {
        roots.push_back(std::filesystem::current_path());
    }
    dbg::DebugService service(policy);
    service.setLaunchRoots(std::move(roots));
    dbg::McpServer server(service);
    server.run(std::cin, std::cout);
    return 0;
}
