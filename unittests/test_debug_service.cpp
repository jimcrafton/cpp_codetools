// cppdebug Phase 3: DebugService commands and the MCP protocol (json5 on the wire), against the real fixture.
#include "dbg/mcp_server.h"
#include "dbg/session.h"

#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

#include <windows.h>

using namespace dbg;

namespace {

uint32_t lineOf(const std::string& marker) {
    std::ifstream in(DEBUG_FIXTURE_SOURCE);
    std::string text;
    uint32_t n = 0;
    while (std::getline(in, text)) {
        ++n;
        if (text.find(marker) != std::string::npos) {
            return n;
        }
    }
    return 0;
}

// A JSON string literal for `s` (backslashes and quotes escaped).
std::string q(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\\' || c == '"') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

std::string launchArgs(const std::string& extra = {}) {
    return "{\"exe\":" + q(DEBUG_FIXTURE_EXE) + extra + "}";
}

const size_t kFirst = 0; // [0] alone would also match the (const char*) overload

} // namespace

TEST(DebugJson, SanitizesDebuggeeStringsAndRoundTrips) {
    EXPECT_EQ(sanitizeUtf8("plain \xc3\xa9 \xf0\x9f\x98\x80\n\t"), "plain \xc3\xa9 \xf0\x9f\x98\x80\n\t");
    std::string bad = sanitizeUtf8(std::string("a\xff" "b\x01" "c\0d", 7));
    EXPECT_EQ(bad, "a\xef\xbf\xbd" "b\xef\xbf\xbd" "c\xef\xbf\xbd" "d");
    EXPECT_EQ(sanitizeUtf8("trunc\xe2\x82"), "trunc\xef\xbf\xbd\xef\xbf\xbd");

    // Through the service's own reply path: an evaluate error echoing hostile text still parses as JSON.
    DebugService svc;
    JsonReply r = svc.callText("debug_evaluate", R"({"expression":"x\u0001\"\\y"})");
    json5::document again;
    ASSERT_FALSE(json5::from_string(toJsonText(r), again));
    EXPECT_FALSE(again["ok"].get_bool());
}

TEST(DebugService, ScenarioLaunchBreakInspectStepExit) {
    DebugService svc;
    svc.setLaunchRoots({std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path()});

    JsonReply r = svc.callText("debug_launch", launchArgs());
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_STREQ(r["state"].get_c_str(), "paused");
    EXPECT_STREQ(r["stop"]["kind"].get_c_str(), "initialBreak");

    r = svc.callText("debug_set_breakpoint",
                     "{\"file\":" + q(DEBUG_FIXTURE_SOURCE) + ",\"line\":" + std::to_string(lineOf("MARK_AFTER")) + "}");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_FALSE(r["breakpoint"]["pending"].get_bool()) << toJsonText(r);

    r = svc.callText("debug_continue", "");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_STREQ(r["state"].get_c_str(), "paused");
    EXPECT_STREQ(r["stop"]["kind"].get_c_str(), "breakpoint");
    EXPECT_STREQ(r["stack"][kFirst]["function"].get_c_str(), "compute");
    EXPECT_STREQ(r["stack"][1]["function"].get_c_str(), "main");
    int64_t version = r["version"].get<int64_t>();

    r = svc.callText("debug_evaluate", R"({"expression":"a + b"})");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_STREQ(r["value"].get_c_str(), "7");

    r = svc.callText("debug_locals", "");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    bool sawSum = false;
    for (json5::value v : json5::array_view(r["locals"])) {
        sawSum = sawSum || (std::string(v["name"].get_c_str()) == "sum" && std::string(v["value"].get_c_str()) == "7");
    }
    EXPECT_TRUE(sawSum) << toJsonText(r);

    // Nested expansion: Player.hp is a child of p.
    r = svc.callText("debug_locals", R"({"depth":2})");
    bool sawHp = false;
    for (json5::value v : json5::array_view(r["locals"])) {
        if (std::string(v["name"].get_c_str()) == "p") {
            for (json5::value k : json5::array_view(v["children"])) {
                sawHp = sawHp || std::string(k["name"].get_c_str()) == "hp";
            }
        }
    }
    EXPECT_TRUE(sawHp) << toJsonText(r);

    r = svc.callText("debug_source", R"({"lines":5})");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_NE(std::string(r["text"].get_c_str()).find("> "), std::string::npos); // the current-line marker

    // Stale guard: a mutation quoting an old version is refused and returns the current snapshot.
    r = svc.callText("debug_step_over", "{\"ifVersion\":" + std::to_string(version - 1) + "}");
    EXPECT_FALSE(r["ok"].get_bool());
    EXPECT_TRUE(r["stale"].get_bool());
    EXPECT_STREQ(r["snapshot"]["state"].get_c_str(), "paused");

    r = svc.callText("debug_step_over", "{\"ifVersion\":" + std::to_string(version) + "}");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_STREQ(r["stop"]["kind"].get_c_str(), "step");

    r = svc.callText("debug_remove_breakpoint", "{\"id\":" + std::to_string(svc.session().snapshot().breakpoints.at(0).id) + "}");
    EXPECT_TRUE(r["ok"].get_bool()) << toJsonText(r);

    r = svc.callText("debug_continue", "");
    EXPECT_STREQ(r["state"].get_c_str(), "exited") << toJsonText(r);
    EXPECT_EQ(r["exitCode"].get<int>(-1), 0);
}

TEST(DebugService, RunToAndTimeoutOnRunningTarget) {
    DebugService svc;
    ASSERT_TRUE(svc.callText("debug_launch", launchArgs())["ok"].get_bool());
    JsonReply r = svc.callText("debug_run_to", "{\"file\":" + q(DEBUG_FIXTURE_SOURCE) + ",\"line\":" + std::to_string(lineOf("MARK_LOCALS")) + "}");
    ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
    EXPECT_EQ(r["current"]["line"].get<int64_t>(), static_cast<int64_t>(lineOf("MARK_LOCALS")));
    EXPECT_EQ(svc.session().snapshot().breakpoints.size(), 0u); // the temporary bp is gone
    svc.callText("debug_stop", "");

    ASSERT_TRUE(svc.callText("debug_launch", launchArgs(",\"args\":\"spin\""))["ok"].get_bool());
    r = svc.callText("debug_continue", R"({"timeoutMs":200})");
    EXPECT_TRUE(r["timedOut"].get_bool()) << toJsonText(r);
    EXPECT_STREQ(r["state"].get_c_str(), "running");
    r = svc.callText("debug_break", "");
    EXPECT_STREQ(r["state"].get_c_str(), "paused") << toJsonText(r);
    r = svc.callText("debug_stop", "");
    EXPECT_STREQ(r["state"].get_c_str(), "exited") << toJsonText(r);
}

TEST(DebugService, PolicyLaunchRootsAndArgumentValidation) {
    DebugService svc(PolicyLevel::Standard);
    JsonReply r = svc.callText("debug_execute", R"({"command":"k"})");
    EXPECT_FALSE(r["ok"].get_bool());
    EXPECT_NE(std::string(r["error"].get_c_str()).find("full"), std::string::npos);

    svc.setPolicy(PolicyLevel::ReadOnly);
    EXPECT_FALSE(svc.callText("debug_evaluate", R"({"expression":"1"})")["ok"].get_bool());
    for (const auto& c : svc.commands()) {
        EXPECT_NE(c.name, "debug_evaluate");
    }

    svc.setPolicy(PolicyLevel::Standard);
    svc.setLaunchRoots({std::filesystem::temp_directory_path() / "cppdebug_no_such_dir"});
    r = svc.callText("debug_launch", launchArgs());
    EXPECT_FALSE(r["ok"].get_bool());
    EXPECT_NE(std::string(r["error"].get_c_str()).find("allowed"), std::string::npos);

    EXPECT_FALSE(svc.callText("debug_nope", "")["ok"].get_bool());
    r = svc.callText("debug_launch", "");
    EXPECT_NE(std::string(r["error"].get_c_str()).find("missing required argument 'exe'"), std::string::npos) << toJsonText(r);
    r = svc.callText("debug_launch", R"({"exe":42})");
    EXPECT_NE(std::string(r["error"].get_c_str()).find("expected string"), std::string::npos) << toJsonText(r);
    r = svc.callText("debug_continue", R"({"timeoutMs":"soon"})");
    EXPECT_NE(std::string(r["error"].get_c_str()).find("expected integer"), std::string::npos) << toJsonText(r);
    EXPECT_FALSE(svc.callText("debug_launch", "{not json")["ok"].get_bool());
    EXPECT_FALSE(svc.callText("debug_stack", "")["ok"].get_bool()); // not paused
}

TEST(DebugService, ASymbolPathThatIsNotLocalNeedsTheFullPolicy) {
    DebugService svc(PolicyLevel::Standard);
    const std::filesystem::path root = std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path();
    svc.setLaunchRoots({root});
    // A missing exe and pid: nothing runs, so only the reason for refusing matters.
    const std::string exe = "\"" + (root / "no_such_program.exe").generic_u8string() + "\"";
    const auto call = [&svc, &exe](const std::string& name, const std::string& symbols) {
        const std::string sym = R"("symbolPath":")" + symbols + R"(")";
        const std::string args = name == "debug_launch" ? R"({"exe":)" + exe + "," + sym + "}"
                                 : name == "debug_attach" ? R"({"pid":4294967291,)" + sym + "}"
                                                          : R"({"path":"C:/no_such.dmp",)" + sym + "}";
        return std::string(svc.callText(name, args)["error"].get_c_str());
    };
    const std::string unc = R"(\\\\symhost.invalid\\syms)";
    const std::string other = R"(srv*C:\\symcache*https://symbols.invalid)";
    const std::string microsoft = R"(srv*C:\\symcache*https://msdl.microsoft.com/download/symbols)";
    for (const char* name : {"debug_launch", "debug_attach", "debug_open_dump"}) {
        EXPECT_NE(call(name, unc).find("is not local"), std::string::npos) << name;
        EXPECT_NE(call(name, other).find("is not local"), std::string::npos) << name;
        EXPECT_EQ(call(name, microsoft).find("is not local"), std::string::npos) << name << ": " << call(name, microsoft);
    }

    // A host that asks the user itself (the IDE), or the full policy: not refused for that.
    svc.setHostChecksSymbolPaths(true);
    EXPECT_EQ(call("debug_launch", unc).find("is not local"), std::string::npos);
    svc.setHostChecksSymbolPaths(false);
    svc.setPolicy(PolicyLevel::Full);
    EXPECT_EQ(call("debug_launch", unc).find("is not local"), std::string::npos);
}

namespace {
unsigned mappedQ(wchar_t letter) {
    if (letter == L'Q') {
        return DRIVE_REMOTE;
    }
    const wchar_t root[] = {letter, L':', L'\\', L'\0'};
    return ::GetDriveTypeW(root);
}
} // namespace

// A mapped drive or a share is refused below full, as a symbol folder and as a dump.
TEST(DebugService, AMappedDriveOrShareIsNotLocal) {
    const paths::DriveTypeFunction previous = paths::setDriveTypeFunction(&mappedQ);
    DebugService svc(PolicyLevel::Standard);
    const auto error = [&svc](const std::string& name, const std::string& args) {
        return std::string(svc.callText(name, args)["error"].get_c_str());
    };
    EXPECT_NE(error("debug_attach", R"({"pid":4294967291,"symbolPath":"Q:\\syms"})").find("is not local"), std::string::npos);
    // The path gate refuses these before anything else (mcp::refusePathArguments).
    EXPECT_NE(error("debug_open_dump", R"({"path":"Q:\\dumps\\a.dmp"})").find("is on a network drive"), std::string::npos);
    EXPECT_NE(error("debug_open_dump", R"({"path":"\\\\host.invalid\\share\\a.dmp"})").find("is on a network share"), std::string::npos);
    EXPECT_EQ(error("debug_open_dump", R"({"path":"C:\\no_such.dmp"})").find("not on a local drive"), std::string::npos);
    paths::setDriveTypeFunction(previous);
}

TEST(DebugMcp, ProtocolOverStdioStreams) {
    DebugService svc;
    McpServer server(svc);
    std::stringstream in;
    in << "\xEF\xBB\xBF" << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})" << "\n"
       << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << "\n"
       << R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" << "\n"
       << R"({"jsonrpc":"2.0","id":"abc","method":"tools/call","params":{"name":"debug_status","arguments":{}}})" << "\n"
       << R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"debug_stack"}})" << "\n"
       << R"({"jsonrpc":"2.0","id":5,"method":"resources/read","params":{"uri":"debug://snapshot"}})" << "\n"
       << R"({"jsonrpc":"2.0","id":6,"method":"nope"})" << "\n"
       << "not json\n";
    std::stringstream out;
    server.run(in, out);

    std::vector<JsonReply> replies;
    std::string line;
    while (std::getline(out, line)) {
        JsonReply d;
        ASSERT_FALSE(json5::from_string(line, d.doc())) << line;
        replies.push_back(std::move(d));
    }
    ASSERT_EQ(replies.size(), 7u); // the notification got no reply
    EXPECT_STREQ(replies[0]["result"]["serverInfo"]["name"].get_c_str(), "cppdebug");

    json5::value tools = replies[1]["result"]["tools"];
    EXPECT_GT(json5::array_view(tools).size(), 20u);
    bool launchHasRequired = false;
    for (json5::value t : json5::array_view(tools)) {
        if (std::string(t["name"].get_c_str()) == "debug_launch") {
            EXPECT_STREQ(t["inputSchema"]["properties"]["exe"]["type"].get_c_str(), "string");
            launchHasRequired = std::string(t["inputSchema"]["required"][kFirst].get_c_str()) == "exe";
        }
    }
    EXPECT_TRUE(launchHasRequired);

    EXPECT_STREQ(replies[2]["id"].get_c_str(), "abc"); // string ids echo
    EXPECT_FALSE(replies[2]["result"]["isError"].get_bool());
    json5::document status;
    ASSERT_FALSE(json5::from_string(replies[2]["result"]["content"][kFirst]["text"].get_c_str(), status));
    EXPECT_STREQ(status["state"].get_c_str(), "idle");

    EXPECT_TRUE(replies[3]["result"]["isError"].get_bool()); // stack while idle
    EXPECT_STREQ(replies[4]["result"]["contents"][kFirst]["mimeType"].get_c_str(), "application/json");
    EXPECT_EQ(replies[5]["error"]["code"].get<int>(), -32601);
    EXPECT_EQ(replies[6]["error"]["code"].get<int>(), -32700);
}

TEST(DebugService, DrivesASessionItDoesNotOwn) {
    DebugSession session;
    {
        DebugService svc(session);
        svc.setLaunchRoots({std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path()});
        JsonReply r = svc.callText("debug_set_breakpoint", R"({"file":"C:/src/a.cpp","line":12})");
        ASSERT_TRUE(r["ok"].get_bool()) << toJsonText(r);
        EXPECT_EQ(&svc.session(), &session);
        // The owner sees what the service did.
        ASSERT_EQ(session.snapshot().breakpoints.size(), 1u);
        EXPECT_EQ(session.snapshot().breakpoints[0].requested.line, 12u);

        svc.setLaunchRoots({"C:/nowhere"});
        r = svc.callText("debug_launch", std::string(R"({"exe":")") + DEBUG_FIXTURE_EXE + R"("})");
        EXPECT_FALSE(r["ok"].get_bool());
        EXPECT_NE(std::string(r["error"].get_c_str()).find("outside"), std::string::npos) << toJsonText(r);

        // No folder: every launch is refused, the fixture's own folder too; roots lift it again.
        svc.refuseAllLaunches();
        EXPECT_TRUE(svc.launchesRefused());
        EXPECT_TRUE(svc.launchRoots().empty());
        r = svc.callText("debug_launch", std::string(R"({"exe":")") + DEBUG_FIXTURE_EXE + R"("})");
        EXPECT_FALSE(r["ok"].get_bool());
        EXPECT_NE(std::string(r["error"].get_c_str()).find("no folder is open"), std::string::npos) << toJsonText(r);
        r = svc.callText("debug_source", std::string(R"({"file":")") + DEBUG_FIXTURE_EXE + R"("})");
        EXPECT_FALSE(r["ok"].get_bool()) << "nor are files outside the stack read";
        svc.setLaunchRoots({std::filesystem::path(DEBUG_FIXTURE_EXE).parent_path()});
        EXPECT_FALSE(svc.launchesRefused());
    }
    // The service is gone; the session and its breakpoint stay.
    EXPECT_EQ(session.snapshot().breakpoints.size(), 1u);
}
