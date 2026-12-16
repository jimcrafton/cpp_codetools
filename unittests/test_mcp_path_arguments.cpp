// The path-argument gate (docs/ide-mcp-security.md §2): every path argument is classified before anything touches it, and a
// share, network drive, device or URL is refused below the full policy.
#include "../ide/McpTools.h"

#include <dbg/service.h>
#include <mcp/path_arguments.h>
#include <paths/paths.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <vector>

using dbg::DebugService;
using mcp::PolicyLevel;

namespace {

const std::string kShare = "\\\\127.0.0.1\\x";

std::string q(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

// Every path the paths library asks the filesystem about while one of these is alive.
class Touches {
public:
    Touches() {
        std::lock_guard<std::mutex> lock(mutex());
        seen().clear();
        previous_ = paths::setTouchObserver(&record);
    }
    ~Touches() { paths::setTouchObserver(previous_); }

    // Touched paths that are not on a local drive (\\server, \\?\UNC, ...).
    std::vector<std::wstring> remote() const {
        std::lock_guard<std::mutex> lock(mutex());
        std::vector<std::wstring> out;
        for (const std::wstring& p : seen()) {
            if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') {
                out.push_back(p);
            }
        }
        return out;
    }

private:
    static std::mutex& mutex() {
        static std::mutex m;
        return m;
    }
    static std::vector<std::wstring>& seen() {
        static std::vector<std::wstring> s;
        return s;
    }
    static void record(const std::wstring& path) {
        std::lock_guard<std::mutex> lock(mutex());
        seen().push_back(path);
    }

    paths::TouchObserver previous_ = nullptr;
};

std::string error(const mcp::JsonReply& r) {
    return r["error"].is_string() ? r["error"].get_c_str() : "";
}

} // namespace

TEST(McpPathArguments, EveryToolParameterThatNamesAPathIsInTheTable) {
    std::vector<mcp::ToolInfo> tools = codetools::ideTools();
    DebugService all(PolicyLevel::Full);
    for (const dbg::CommandInfo& c : all.commands()) {
        tools.push_back({c.name, c.description, c.params, c.required});
    }
    std::set<std::pair<std::string, std::string>> declared;
    for (const mcp::ToolInfo& t : tools) {
        for (const mcp::ParamInfo& p : t.params) {
            declared.insert({t.name, p.name});
            if (mcp::namesAPath(p.name)) {
                EXPECT_TRUE(mcp::isPathArgument(t.name, p.name)) << t.name << "." << p.name << " is not in mcp::pathArguments()";
            }
        }
    }
    // And the table names only arguments that exist, so a renamed one doesn't leave a dead row.
    for (const mcp::PathArgument& a : mcp::pathArguments()) {
        EXPECT_EQ(declared.count({a.tool, a.argument}), 1u) << a.tool << "." << a.argument << " is not a tool parameter";
    }
}

TEST(McpPathArguments, AShareIsRefusedForEveryPathArgumentBelowFull) {
    Touches touches;
    for (const mcp::PathArgument& a : mcp::pathArguments()) {
        json5::document args;
        json5::from_string("{" + q(a.argument) + ":" + q(kShare + "\\a.cpp") + "}", args);
        for (PolicyLevel level : {PolicyLevel::ReadOnly, PolicyLevel::Standard}) {
            const std::string why = mcp::refusePathArguments(a.tool, args, level, false);
            EXPECT_NE(why.find("network share"), std::string::npos) << a.tool << "." << a.argument << ": " << why;
            EXPECT_NE(why.find("Windows sign-in"), std::string::npos) << why;
        }
        EXPECT_EQ(mcp::refusePathArguments(a.tool, args, PolicyLevel::Full, false), "") << "full trusts the client";
        const std::string asked = mcp::refusePathArguments(a.tool, args, PolicyLevel::Standard, true);
        EXPECT_EQ(asked.empty(), std::string(a.tool) == "debug_open_dump") << a.tool << ": only dumps are left to the host's question";
    }
    EXPECT_TRUE(touches.remote().empty());
}

TEST(McpPathArguments, EachKindIsNamedAndLocalOrRelativePathsPass) {
    const auto why = [](const std::string& path) {
        json5::document args;
        json5::from_string("{\"path\":" + q(path) + "}", args);
        return mcp::refusePathArguments("open_document", args, PolicyLevel::Standard, false);
    };
    EXPECT_NE(why("\\\\?\\UNC\\127.0.0.1\\x\\a.cpp").find("network share"), std::string::npos);
    EXPECT_NE(why("//127.0.0.1/x/a.cpp").find("network share"), std::string::npos);
    EXPECT_NE(why("\\\\.\\pipe\\x").find("device"), std::string::npos);
    EXPECT_NE(why("file://127.0.0.1/x/a.cpp").find("URL"), std::string::npos);
    EXPECT_EQ(why("C:\\Windows\\win.ini"), "");
    EXPECT_EQ(why("src\\a.cpp"), "") << "relative: the tool resolves it against its own folder";
    EXPECT_EQ(why(""), "");
    json5::document none;
    json5::from_string("{}", none);
    EXPECT_EQ(mcp::refusePathArguments("open_document", none, PolicyLevel::Standard, false), "");
    EXPECT_EQ(mcp::refusePathArguments("ide_status", none, PolicyLevel::Standard, false), "");
}

// The debugger's own server: each tool with a path on a share is refused by the gate, before the session sees it.
TEST(McpPathArguments, TheDebuggerRefusesSharesBeforeTouchingThem) {
    Touches touches;
    DebugService svc(PolicyLevel::Standard);
    const std::filesystem::path root = std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path();
    svc.setLaunchRoots({root});
    const std::string exe = q(DEBUG_FIXTURE_EXE);
    const std::string share = q(kShare + "\\a.cpp");
    const std::pair<const char*, std::string> calls[] = {
        {"debug_launch", "{\"exe\":" + q(kShare + "\\a.exe") + "}"},
        {"debug_launch", "{\"exe\":" + exe + ",\"cwd\":" + q(kShare) + "}"},
        {"debug_open_dump", "{\"path\":" + q(kShare + "\\crash.dmp") + "}"},
        {"debug_source", "{\"file\":" + share + "}"},
        {"debug_set_breakpoint", "{\"file\":" + share + ",\"line\":3}"},
        {"debug_run_to", "{\"file\":" + share + ",\"line\":3}"},
    };
    for (const auto& [tool, args] : calls) {
        const mcp::JsonReply r = svc.callText(tool, args);
        EXPECT_FALSE(r["ok"].get_bool(true)) << tool << " " << args;
        EXPECT_NE(error(r).find("network share"), std::string::npos) << tool << ": " << error(r);
    }
    const dbg::Snapshot after = svc.session().snapshot();
    EXPECT_EQ(after.state, dbg::SessionState::Idle) << "nothing was launched or opened";
    EXPECT_TRUE(after.breakpoints.empty());
    EXPECT_TRUE(touches.remote().empty());
}

// Under the full policy the gate lets a share through; the launch-root check must still not open it to decide.
TEST(McpPathArguments, TheLaunchRootCheckDoesNotTouchAShare) {
    Touches touches;
    DebugService svc(PolicyLevel::Full);
    svc.setLaunchRoots({std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path()});
    const mcp::JsonReply source = svc.callText("debug_source", "{\"file\":" + q(kShare + "\\a.cpp") + "}");
    EXPECT_NE(error(source).find("outside the allowed folders"), std::string::npos) << error(source);
    const mcp::JsonReply launch = svc.callText("debug_launch", "{\"exe\":" + q(kShare + "\\a.exe") + "}");
    EXPECT_NE(error(launch).find("outside the allowed launch folders"), std::string::npos) << error(launch);
    EXPECT_TRUE(touches.remote().empty());
}
