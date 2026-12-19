// mcp library: the JSON helpers, the protocol over a provider, and the named-pipe transport.
#include "mcp/json.h"
#include "mcp/pipe.h"
#include "mcp/server.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#include <tlhelp32.h>

#include <chrono>
#include <filesystem>
#include <sstream>
#include <mutex>
#include <thread>

namespace {

mcp::JsonReply parse(const std::string& text) {
    mcp::JsonReply reply;
    EXPECT_FALSE(json5::from_string(text, reply.doc())) << text;
    return reply;
}

class EchoProvider : public mcp::ToolProvider {
public:
    std::vector<mcp::ToolInfo> tools() override {
        return {{"echo", "Echoes text.", {{"text", "string", "What to echo."}, {"items", "array", "A list."}}, {"text"}}};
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

TEST(McpJson, ResultBuilderCopiesAWholeValue) {
    mcp::JsonReply source = parse(R"({"tree":{"name":"a","kids":[{"n":1},"x",true,null]},"n":2.5})");
    mcp::ResultBuilder b;
    b.value("copy", source.doc()).str("after", "y");
    EXPECT_EQ(mcp::toJsonText(b.finish()),
              R"({"ok":true,"copy":{"tree":{"name":"a","kids":[{"n":1},"x",true,null]},"n":2.5},"after":"y"})");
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
    const json5::value items = replies[1]["result"]["tools"][0]["inputSchema"]["properties"]["items"];
    EXPECT_STREQ(items["type"].get_c_str(), "array");
    EXPECT_STREQ(items["items"]["type"].get_c_str(), "object") << "an array parameter's elements are objects";
    const std::string called = replies[2]["result"]["content"][0]["text"].get_c_str();
    EXPECT_NE(called.find("\"text\":\"hi\""), std::string::npos) << called;
    EXPECT_FALSE(replies[2]["result"]["isError"].get_bool());
    EXPECT_STREQ(replies[3]["result"]["contents"][0]["text"].get_c_str(), "hello");
    EXPECT_FALSE(replies[4]["error"].is_null());
}

// Claude Code 2.1.348 sends _meta keys like "claudecode/toolUseId": quoted keys were parsed as identifiers, the
// line failed, and the error reply carried "id":0, so the client waited forever (Claude panel C-0 spike).
TEST(McpJson, QuotedKeysMayHoldAnyCharacterAndADefaultValueIsNull) {
    mcp::JsonReply r = parse(R"({"a.b":1,"x/y":2,"":3,"1st":4,"q\"t":5,'single.q':6,bare_ok:7})");
    EXPECT_EQ(r["a.b"].get<double>(), 1);
    EXPECT_EQ(r["x/y"].get<double>(), 2);
    double emptyKey = 0;   // operator[] never finds "" (json5's lookup skips an empty key), so walk the members
    for (auto member : json5::object_view(r.doc())) {
        if (member.first[0] == '\0') {
            emptyKey = member.second.get<double>();
        }
    }
    EXPECT_EQ(emptyKey, 3);
    EXPECT_EQ(r["1st"].get<double>(), 4);
    EXPECT_EQ(r["q\"t"].get<double>(), 5);
    EXPECT_EQ(r["single.q"].get<double>(), 6);
    EXPECT_EQ(r["bare_ok"].get<double>(), 7);
    EXPECT_TRUE(json5::value().is_null());
}

TEST(McpServer, AToolCallWithMetaKeysIsAnsweredAndAParseErrorHasANullId) {
    EchoProvider provider;
    mcp::Server server({"echo", "1", ""}, provider);
    std::optional<std::string> called = server.handleLine(
        R"({"method":"tools/call","params":{"name":"echo","arguments":{"text":"hi"},)"
        R"("_meta":{"claudecode/toolUseId":"toolu_1","io.modelcontextprotocol/protocolVersion":"2026-07-28"}},"jsonrpc":"2.0","id":3})");
    ASSERT_TRUE(called.has_value());
    mcp::JsonReply reply = parse(*called);
    EXPECT_EQ(reply["id"].get<double>(), 3);
    EXPECT_TRUE(reply["error"].is_null()) << *called;

    std::optional<std::string> bad = server.handleLine("{\"id\":4,");
    ASSERT_TRUE(bad.has_value());
    mcp::JsonReply error = parse(*bad);
    EXPECT_TRUE(error["id"].is_null()) << *bad;
    EXPECT_EQ(error["error"]["code"].get<double>(), -32700);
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

namespace {

std::wstring testPipeName(const wchar_t* what) {
    return L"\\\\.\\pipe\\codetools-mcp-test-" + std::wstring(what) + L"-" + std::to_wstring(::GetCurrentProcessId());
}

std::wstring ownImageName() {
    wchar_t path[MAX_PATH] = L"";
    ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring full(path);
    return full.substr(full.find_last_of(L"\\/") + 1);
}

// Waits (briefly) for the server to see its clients go.
void waitForNoClients(const mcp::PipeServer& server) {
    for (int i = 0; i < 200 && server.clientCount() > 0; ++i) {
        ::Sleep(10);
    }
}

} // namespace

TEST(McpPipe, TheNameAndSidComeFromTheCurrentUser) {
    const std::wstring name = mcp::userPipeName(L"codetools-mcp");
    EXPECT_EQ(name.rfind(L"\\\\.\\pipe\\codetools-mcp-", 0), 0u);
    EXPECT_GT(name.size(), std::wstring(L"\\\\.\\pipe\\codetools-mcp-").size());
    EXPECT_EQ(mcp::currentUserSid().rfind(L"S-1-", 0), 0u);
    mcp::PipeServer unnamed(L"", [](std::string) { return std::optional<std::string>(); });
    EXPECT_FALSE(unnamed.start()) << "an empty name (unreadable user name) must not be served";
}

// docs/ide-mcp-security.md §1: a protected DACL with one entry, for this user.
TEST(McpPipe, TheDaclGrantsOnlyTheCurrentUser) {
    const std::wstring name = testPipeName(L"dacl");
    mcp::PipeServer pipe(name, [](std::string) { return std::optional<std::string>(); });
    ASSERT_TRUE(pipe.start());
    HANDLE handle = ::CreateFileW(name.c_str(), READ_CONTROL, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE) << ::GetLastError();
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    ASSERT_EQ(::GetSecurityInfo(handle, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &descriptor),
              static_cast<DWORD>(ERROR_SUCCESS));
    ASSERT_NE(dacl, nullptr);
    EXPECT_EQ(dacl->AceCount, 1);
    void* ace = nullptr;
    ASSERT_TRUE(::GetAce(dacl, 0, &ace));
    EXPECT_EQ(static_cast<ACE_HEADER*>(ace)->AceType, ACCESS_ALLOWED_ACE_TYPE);
    PSID user = nullptr;
    ASSERT_TRUE(::ConvertStringSidToSidW(mcp::currentUserSid().c_str(), &user));
    EXPECT_TRUE(::EqualSid(&static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart, user));
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    ASSERT_TRUE(::GetSecurityDescriptorControl(descriptor, &control, &revision));
    EXPECT_TRUE((control & SE_DACL_PROTECTED) != 0) << "inherited entries would widen it";
    ::LocalFree(user);
    ::LocalFree(descriptor);
    ::CloseHandle(handle);
}

TEST(McpPipe, AClientRefusesAServerWithAnotherImageName) {
    const std::wstring name = testPipeName(L"image");
    mcp::PipeServer pipe(name, [](std::string) { return std::optional<std::string>(); });
    ASSERT_TRUE(pipe.start());

    mcp::PipeClient::ConnectOptions expectIde;
    expectIde.serverImageName = L"codetools.exe";
    mcp::PipeClient refused;
    const auto started = ::GetTickCount64();
    EXPECT_FALSE(refused.connect(name, 5000, expectIde));
    EXPECT_LT(::GetTickCount64() - started, 2000u) << "a refusal must not wait out the timeout";
    EXPECT_TRUE(refused.refused());
    const std::wstring own = ownImageName();
    EXPECT_NE(refused.error().find(std::filesystem::path(own).u8string()), std::string::npos) << refused.error();

    mcp::PipeClient::ConnectOptions expectSelf;
    expectSelf.serverImageName = own;
    mcp::PipeClient accepted;
    EXPECT_TRUE(accepted.connect(name, 2000, expectSelf)) << accepted.error();
    EXPECT_FALSE(accepted.refused());
}

// docs/ide-mcp-security.md §4.
TEST(McpPipe, FinishedClientThreadsAreJoined) {
    const std::wstring name = testPipeName(L"reap");
    mcp::PipeServer pipe(name, [](std::string) { return std::optional<std::string>(); });
    ASSERT_TRUE(pipe.start());
    for (int i = 0; i < 10; ++i) {
        mcp::PipeClient client;
        ASSERT_TRUE(client.connect(name, 2000));
        client.close();
        waitForNoClients(pipe);
        ::Sleep(20);   // the thread marks itself done just after the count drops
    }
    mcp::PipeClient last;
    ASSERT_TRUE(last.connect(name, 2000));
    for (int i = 0; i < 200 && pipe.clientCount() == 0; ++i) {
        ::Sleep(10);
    }
    EXPECT_EQ(pipe.clientThreadCount(), 1u) << "only the connected client's thread is kept";
}

TEST(McpPipe, AnOverlongLineGetsAParseErrorAndIsDropped) {
    const std::wstring name = testPipeName(L"cap");
    int handled = 0;
    mcp::PipeServer pipe(name, [&handled](std::string) {
        ++handled;
        return std::optional<std::string>();
    });
    ASSERT_TRUE(pipe.start());
    mcp::PipeClient client;
    ASSERT_TRUE(client.connect(name, 2000));
    const std::string chunk(1 << 20, 'x');
    std::thread writer([&client, &chunk]() {
        for (std::size_t sent = 0; sent <= mcp::PipeServer::kMaxLineBytes; sent += chunk.size()) {
            if (!client.write(chunk.data(), chunk.size())) {
                break;
            }
        }
    });
    std::string got;
    char buffer[4096];
    std::size_t n = 0;
    while (client.read(buffer, sizeof(buffer), n)) {
        got.append(buffer, n);
    }
    writer.join();
    EXPECT_NE(got.find("-32700"), std::string::npos) << got;
    EXPECT_EQ(handled, 0);
    waitForNoClients(pipe);
    EXPECT_EQ(pipe.clientCount(), 0);

    // A client that sends an overlong line and then never reads (nor closes) can't hold the server: it is dropped after
    // the grace time, and stop() returns at once even while it is being dropped.
    for (const bool stopEarly : {false, true}) {
        HANDLE raw = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        ASSERT_NE(raw, INVALID_HANDLE_VALUE) << ::GetLastError();
        for (std::size_t sent = 0; sent <= mcp::PipeServer::kMaxLineBytes; sent += chunk.size()) {
            DWORD wrote = 0;
            if (!::WriteFile(raw, chunk.data(), static_cast<DWORD>(chunk.size()), &wrote, nullptr)) {
                break;
            }
        }
        const auto start = std::chrono::steady_clock::now();
        if (stopEarly) {
            pipe.stop();
        } else {
            for (int i = 0; i < 500 && pipe.clientCount() > 0; ++i) {
                ::Sleep(10);
            }
        }
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        EXPECT_EQ(pipe.clientCount(), 0) << (stopEarly ? "after stop()" : "after the grace time");
        EXPECT_LT(took, stopEarly ? 500 : static_cast<long long>(mcp::PipeServer::kOverlongGraceMs) + 1500) << (stopEarly ? "stop()" : "dropping");
        ::CloseHandle(raw);
    }
}

TEST(McpPipe, TheServerKnowsTheClientProcessAndItsParent) {
    const std::wstring name = testPipeName(L"who");
    std::mutex mutex;
    std::vector<std::pair<mcp::ClientProcess, bool>> events;
    mcp::ClientProcess calling;
    mcp::PipeServer pipe(name, [&](std::string) {
        std::lock_guard<std::mutex> lock(mutex);
        if (const mcp::ClientProcess* c = mcp::PipeServer::callingClient()) {
            calling = *c;
        }
        return std::optional<std::string>("ok");
    });
    pipe.setConnectionHandler([&](const mcp::ClientProcess& c, bool connected) {
        std::lock_guard<std::mutex> lock(mutex);
        events.emplace_back(c, connected);
    });
    ASSERT_TRUE(pipe.start());
    EXPECT_EQ(mcp::PipeServer::callingClient(), nullptr) << "not on a client thread";

    mcp::PipeClient client;
    ASSERT_TRUE(client.connect(name, 2000));
    ASSERT_TRUE(client.write("x\n", 2));
    char buffer[16];
    std::size_t got = 0;
    ASSERT_TRUE(client.read(buffer, sizeof(buffer), got));
    client.close();
    waitForNoClients(pipe);
    for (int i = 0; i < 200; ++i) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (events.size() >= 2) {
                break;
            }
        }
        ::Sleep(10);
    }

    // This process is the client; its parent is whatever started the test.
    wchar_t own[MAX_PATH] = L"";
    ::GetModuleFileNameW(nullptr, own, MAX_PATH);
    DWORD parent = 0;
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more; more = ::Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == ::GetCurrentProcessId()) {
            parent = entry.th32ParentProcessID;
        }
    }
    ::CloseHandle(snapshot);

    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_TRUE(events[0].second);
    EXPECT_FALSE(events[1].second);
    EXPECT_EQ(events[0].first.id, events[1].first.id);
    const mcp::ClientProcess& c = events[0].first;
    EXPECT_EQ(c.pid, ::GetCurrentProcessId());
    EXPECT_EQ(_wcsicmp(c.image.c_str(), std::filesystem::path(own).filename().c_str()), 0) << std::filesystem::path(c.image).u8string();
    EXPECT_EQ(c.parentPid, parent);
    EXPECT_FALSE(c.parentImage.empty());
    EXPECT_EQ(calling.id, c.id) << "the line handler sees the same client";
    EXPECT_EQ(calling.pid, c.pid);
    const std::string text = c.describe();
    EXPECT_NE(text.find(" via "), std::string::npos) << text;
    EXPECT_NE(text.find("(pid " + std::to_string(::GetCurrentProcessId()) + ")"), std::string::npos) << text;
    EXPECT_EQ(c.shortName(), std::filesystem::path(c.parentImage).u8string());
}

TEST(McpPipe, AProcessIsKnownByItsImageAndCreationTime) {
    std::wstring image;
    unsigned long long created = 0;
    ASSERT_TRUE(mcp::processImage(::GetCurrentProcessId(), image, &created));
    EXPECT_EQ(_wcsicmp(image.c_str(), ownImageName().c_str()), 0);
    EXPECT_NE(created, 0u);
    unsigned long long again = 0;
    ASSERT_TRUE(mcp::processImage(::GetCurrentProcessId(), image, &again));
    EXPECT_EQ(again, created) << "the same process, the same time";

    // A child has its own creation time, and once it has exited (last handle closed) its pid is no process.
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    std::wstring command = L"cmd.exe /c exit 0";
    ASSERT_TRUE(::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi));
    unsigned long long child = 0;
    EXPECT_TRUE(mcp::processImage(pi.dwProcessId, image, &child));
    EXPECT_NE(child, created);
    ::ResumeThread(pi.hThread);
    ::WaitForSingleObject(pi.hProcess, 10000);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    EXPECT_FALSE(mcp::processImage(pi.dwProcessId, image, &child));
    EXPECT_FALSE(mcp::processImage(0, image));
}