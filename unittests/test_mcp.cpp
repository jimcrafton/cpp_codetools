// mcp library: the JSON helpers, the protocol over a provider, and the named-pipe transport.
#include "mcp/json.h"
#include "mcp/pipe.h"
#include "mcp/server.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <sstream>

namespace {

mcp::JsonReply parse(const std::string& text) {
    mcp::JsonReply reply;
    EXPECT_FALSE(json5::from_string(text, reply.doc())) << text;
    return reply;
}

class EchoProvider : public mcp::ToolProvider {
public:
    std::vector<mcp::ToolInfo> tools() override {
        return {{"echo", "Echoes text.", {{"text", "string", "What to echo."}}, {"text"}}};
    }
    mcp::JsonReply call(const std::string& name, const json5::value& args) override {
        if (name != "echo") {
            return mcp::errorResult("unknown tool " + name);
        }
        return mcp::ResultBuilder().str("text", mcp::jget(args, "text").get_c_str()).finish();
    }
    std::vector<mcp::ResourceInfo> resources() override { return {{"echo://hello", "Hello", "A greeting", "text/plain"}}; }
    std::optional<std::string> readResource(const std::string& uri) override {
        if (uri == "echo://hello") {
            return std::string("hello");
        }
        return std::nullopt;
    }
};

} // namespace

TEST(McpJson, ResultBuilderNestsArraysAndObjects) {
    mcp::ResultBuilder b;
    b.str("name", "x").num("count", 2).beginArray("items");
    b.beginObject().str("id", "a").boolean("on", true).end();
    b.str("", "plain");
    b.end();
    b.beginObject("inner").num("n", 3).end();
    const std::string text = mcp::toJsonText(b.finish());
    EXPECT_EQ(text, R"({"ok":true,"name":"x","count":2,"items":[{"id":"a","on":true},"plain"],"inner":{"n":3}})");
}

TEST(McpJson, ResultBuilderSanitizesAndClosesOpenContainers) {
    mcp::ResultBuilder b;
    b.str("bad", std::string("a\x01" "b\xFF", 4)).beginArray("open").num("", 1);
    mcp::JsonReply r = b.finish();
    EXPECT_STREQ(r["bad"].get_c_str(), "a\xEF\xBF\xBD" "b\xEF\xBF\xBD");
    EXPECT_EQ(mcp::toJsonText(r), "{\"ok\":true,\"bad\":\"a\xEF\xBF\xBD" "b\xEF\xBF\xBD\",\"open\":[1]}");
}

TEST(McpJson, ErrorResultAndValueText) {
    mcp::JsonReply e = mcp::errorResult("boom");
    EXPECT_FALSE(e["ok"].get_bool());
    EXPECT_STREQ(e["error"].get_c_str(), "boom");
    mcp::JsonReply args = parse(R"({"path":"C:\\x","n":[1,2]})");
    EXPECT_EQ(mcp::valueText(args.doc()), R"({"path":"C:\\x","n":[1,2]})");
    EXPECT_TRUE(mcp::jget(args.doc(), "missing").is_null());
}

TEST(McpServer, ProtocolOverAProvider) {
    EchoProvider provider;
    mcp::Server server({"echo", "1.2.3", "Echo things."}, provider);
    std::stringstream in;
    in << R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18"}})" << "\n"
       << R"({"jsonrpc":"2.0","method":"notifications/initialized"})" << "\n"
       << R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" << "\n"
       << R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"echo","arguments":{"text":"hi"}}})" << "\n"
       << R"({"jsonrpc":"2.0","id":4,"method":"resources/read","params":{"uri":"echo://hello"}})" << "\n"
       << R"({"jsonrpc":"2.0","id":5,"method":"resources/read","params":{"uri":"echo://nope"}})" << "\n";
    std::stringstream out;
    server.run(in, out);
    std::vector<mcp::JsonReply> replies;
    std::string line;
    while (std::getline(out, line)) {
        replies.push_back(parse(line));
    }
    ASSERT_EQ(replies.size(), 5u);
    EXPECT_STREQ(replies[0]["result"]["serverInfo"]["name"].get_c_str(), "echo");
    EXPECT_STREQ(replies[0]["result"]["serverInfo"]["version"].get_c_str(), "1.2.3");
    EXPECT_STREQ(replies[0]["result"]["instructions"].get_c_str(), "Echo things.");
    EXPECT_STREQ(replies[1]["result"]["tools"][0]["name"].get_c_str(), "echo");
    const std::string called = replies[2]["result"]["content"][0]["text"].get_c_str();
    EXPECT_NE(called.find("\"text\":\"hi\""), std::string::npos) << called;
    EXPECT_FALSE(replies[2]["result"]["isError"].get_bool());
    EXPECT_STREQ(replies[3]["result"]["contents"][0]["text"].get_c_str(), "hello");
    EXPECT_FALSE(replies[4]["error"].is_null());
}

TEST(McpPipe, RoundTripAndSecondServerRefused) {
    const std::wstring name = L"\\\\.\\pipe\\codetools-mcp-test-" + std::to_wstring(::GetCurrentProcessId());
    EchoProvider provider;
    mcp::Server server({"echo", "1", ""}, provider);
    mcp::PipeServer pipe(name, [&server](std::string line) { return server.handleLine(std::move(line)); });
    ASSERT_TRUE(pipe.start());

    mcp::PipeServer second(name, [](std::string) { return std::optional<std::string>(); });
    EXPECT_FALSE(second.start());

    for (int round = 0; round < 2; ++round) {   // a second client after the first leaves
        mcp::PipeClient client;
        ASSERT_TRUE(client.connect(name, 2000));
        const std::string request = R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"echo","arguments":{"text":"pipe"}}})" "\n";
        // Split across two writes: the server frames by newline.
        ASSERT_TRUE(client.write(request.data(), 10));
        ASSERT_TRUE(client.write(request.data() + 10, request.size() - 10));
        std::string got;
        char buffer[4096];
        std::size_t n = 0;
        while (got.find('\n') == std::string::npos && client.read(buffer, sizeof(buffer), n)) {
            got.append(buffer, n);
        }
        ASSERT_NE(got.find('\n'), std::string::npos);
        mcp::JsonReply reply = parse(got.substr(0, got.find('\n')));
        EXPECT_EQ(reply["id"].get<int>(), 7);
        EXPECT_NE(std::string(reply["result"]["content"][0]["text"].get_c_str()).find("pipe"), std::string::npos);
    }
    pipe.stop();
    mcp::PipeClient late;
    EXPECT_FALSE(late.connect(name, 200));
}
