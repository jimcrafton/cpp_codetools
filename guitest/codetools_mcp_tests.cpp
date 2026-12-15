// GUI tests of the IDE's MCP safety (docs/ide-mcp-security.md §2, §3): a real codetools.exe serving its own test pipe
// (--mcp-pipe) with its own settings file (--settings), driven by an MCP client here and by SendInput on the request bar.

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <string>

namespace {

namespace fs = std::filesystem;

// Two project folders and the IDE's session and settings files, removed again.
class McpFolders {
public:
    McpFolders() {
        root_ = fs::temp_directory_path() / ("codetools_gui_mcp_" + std::to_string(::GetTickCount64()));
        fs::create_directories(first());
        fs::create_directories(second());
    }
    ~McpFolders() {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }
    fs::path first() const { return root_ / "first"; }
    fs::path second() const { return root_ / "second"; }
    fs::path session() const { return root_ / "session.json5"; }
    fs::path settings() const { return root_ / "settings.json5"; }
    void writeSettings(const std::string& text) const { std::ofstream(settings(), std::ios::binary) << text; }

private:
    fs::path root_;
};

std::string pipeName() {
    return "\\\\.\\pipe\\codetools-guitest-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64());
}

guitest::App launchServing(const McpFolders& folders, const std::string& pipe) {
    return guitest::App(CODETOOLS_EXE, { folders.first().string(), "--session", folders.session().string(), "--settings",
                                         folders.settings().string(), "--mcp-pipe", pipe });
}

// JSON string escaping for paths and plain text.
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

// A forward-slash, lower-case path, to compare what the IDE reports with what was asked.
std::string canonical(std::string path) {
    for (char& c : path) {
        c = c == '\\' ? '/' : static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    }
    while (!path.empty() && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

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

bool waitFor(std::chrono::milliseconds timeout, const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        ::Sleep(100);
    }
    return false;
}

bool barShown(guitest::App& app) {
    return app.property("mcpRequestBar", "visible") == "true";
}

std::string openFolder(McpClient& client) {
    return canonical(client.call("ide_status")["folder"].get_c_str());
}

// A call on a worker thread (it waits for the user), answered with `button` on the bar; `question` gets the bar's text.
mcp::JsonReply callAnswering(guitest::App& app, const std::function<mcp::JsonReply()>& call, const std::string& button,
                             std::string* question = nullptr) {
    std::future<mcp::JsonReply> reply = std::async(std::launch::async, call);
    if (!waitFor(std::chrono::seconds(10), [&app]() { return barShown(app); })) {
        ADD_FAILURE() << "the request bar did not show";
    } else {
        if (question != nullptr) {
            *question = app.property("mcpRequestText", "text");
        }
        app.click(button);
    }
    return reply.get();
}

mcp::JsonReply openAnswering(guitest::App& app, McpClient& client, const fs::path& folder, const std::string& button) {
    return callAnswering(
        app, [&client, folder]() { return client.call("open_folder", R"({"path":)" + quoted(folder.string()) + "}"); }, button);
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

TEST(CodetoolsMcpGui, OpenFolderFromMcpWaitsForTheUsersAnswer) {
    McpFolders folders;
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    EXPECT_FALSE(barShown(app));

    mcp::JsonReply denied = openAnswering(app, client, folders.second(), "mcpDenyButton");
    EXPECT_FALSE(denied["ok"].get_bool(true));
    EXPECT_NE(std::string(denied["error"].get_c_str()).find("declined"), std::string::npos) << denied["error"].get_c_str();
    EXPECT_FALSE(barShown(app));
    EXPECT_EQ(openFolder(client), canonical(folders.first().string()));

    mcp::JsonReply always = openAnswering(app, client, folders.second(), "mcpAlwaysAllowButton");
    EXPECT_TRUE(always["ok"].get_bool(false)) << always["error"].get_c_str();
    EXPECT_EQ(openFolder(client), canonical(folders.second().string()));

    // The first folder was the user's own choice, but it is not open now and was never approved: asked again.
    mcp::JsonReply allowed = openAnswering(app, client, folders.first(), "mcpAllowButton");
    EXPECT_TRUE(allowed["ok"].get_bool(false)) << allowed["error"].get_c_str();
    EXPECT_EQ(openFolder(client), canonical(folders.first().string()));

    // "Always allow" is remembered: no bar this time.
    mcp::JsonReply remembered = client.call("open_folder", R"({"path":)" + quoted(folders.second().string()) + "}");
    EXPECT_TRUE(remembered["ok"].get_bool(false)) << remembered["error"].get_c_str();
    EXPECT_STREQ(remembered["approval"].get_c_str(), "already approved");
    EXPECT_FALSE(barShown(app));
    EXPECT_EQ(openFolder(client), canonical(folders.second().string()));
}

TEST(CodetoolsMcpGui, ThePolicyLevelHidesAndRefusesToolsAndFollowsTheSettingsFile) {
    McpFolders folders;
    folders.writeSettings(R"({ mcp: { policy: "read-only" } })");
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    McpClient client(pipe);

    const std::string readOnly = client.toolNames();
    EXPECT_NE(readOnly.find(",read_document,"), std::string::npos) << readOnly;
    EXPECT_NE(readOnly.find(",debug_stack,"), std::string::npos) << readOnly;
    EXPECT_EQ(readOnly.find(",edit_document,"), std::string::npos) << readOnly;
    EXPECT_EQ(readOnly.find(",open_folder,"), std::string::npos) << readOnly;
    EXPECT_EQ(readOnly.find(",debug_launch,"), std::string::npos) << readOnly;
    mcp::JsonReply refused = client.call("open_folder", R"({"path":)" + quoted(folders.second().string()) + "}");
    EXPECT_FALSE(refused["ok"].get_bool(true));
    EXPECT_NE(std::string(refused["error"].get_c_str()).find("needs the standard"), std::string::npos) << refused["error"].get_c_str();
    EXPECT_FALSE(barShown(app));

    // The IDE watches the file: standard takes effect without a restart.
    folders.writeSettings(R"({ mcp: { policy: "standard" } })");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client]() { return client.toolNames().find(",edit_document,") != std::string::npos; }));
    const std::string standard = client.toolNames();
    EXPECT_NE(standard.find(",open_folder,"), std::string::npos) << standard;
    EXPECT_EQ(standard.find(",debug_execute,"), std::string::npos) << standard;

    // Standard runs only the commands marked safe for MCP.
    mcp::JsonReply commands = client.call("list_commands");
    EXPECT_STREQ(commands["policy"].get_c_str(), "standard");
    const json5::value list = commands["commands"];
    bool sawSave = false;
    bool sawExit = false;
    for (std::size_t i = 0; i < json5::array_view(list).size(); ++i) {
        const std::string id = list[i]["id"].get_c_str();
        if (id == "file.save") {
            sawSave = true;
            EXPECT_TRUE(list[i]["allowed"].get_bool(false));
        }
        if (id == "file.exit") {
            sawExit = true;
            EXPECT_FALSE(list[i]["allowed"].get_bool(true));
        }
    }
    EXPECT_TRUE(sawSave && sawExit);
    mcp::JsonReply exit = client.call("run_command", R"({"id":"file.exit"})");
    EXPECT_FALSE(exit["ok"].get_bool(true));
    EXPECT_NE(std::string(exit["error"].get_c_str()).find("not allowed"), std::string::npos) << exit["error"].get_c_str();
    EXPECT_STREQ(client.call("ide_status")["ok"].get_bool(false) ? "alive" : "gone", "alive");
}

TEST(CodetoolsMcpGui, ChangingAFileOutsideTheOpenFolderAsksTheUserFirst) {
    McpFolders folders;
    const fs::path inside = folders.first() / "inside.txt";
    const fs::path outside = folders.second() / "outside.txt";
    std::ofstream(inside, std::ios::binary) << "hello\n";
    std::ofstream(outside, std::ios::binary) << "hello\n";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto edit = [&client](const fs::path& file) {
        return client.call("edit_document", R"({"path":)" + quoted(file.string()) + R"(,"oldText":"hello","newText":"bye"})");
    };

    // Under the open folder: no question.
    mcp::JsonReply nearby = edit(inside);
    EXPECT_TRUE(nearby["ok"].get_bool(false)) << nearby["error"].get_c_str();
    EXPECT_FALSE(barShown(app));

    std::string question;
    mcp::JsonReply denied = callAnswering(app, [&edit, outside]() { return edit(outside); }, "mcpDenyButton", &question);
    EXPECT_NE(question.find("outside.txt"), std::string::npos) << question;
    EXPECT_NE(question.find("outside the open folder"), std::string::npos) << question;
    // Who is asking, from the OS: this test process is the client.
    const std::string self = "codetools_guitests.exe (pid " + std::to_string(::GetCurrentProcessId()) + ")";
    EXPECT_NE(question.find(self), std::string::npos) << question;
    EXPECT_FALSE(denied["ok"].get_bool(true));
    EXPECT_NE(std::string(denied["error"].get_c_str()).find("declined"), std::string::npos) << denied["error"].get_c_str();

    mcp::JsonReply allowed = callAnswering(app, [&edit, outside]() { return edit(outside); }, "mcpAllowButton");
    EXPECT_TRUE(allowed["ok"].get_bool(false)) << allowed["error"].get_c_str();

    // "Allow" covers the file until codetools closes: saving it does not ask again.
    mcp::JsonReply saved = client.call("save_document", R"({"path":)" + quoted(outside.string()) + "}");
    EXPECT_TRUE(saved["ok"].get_bool(false)) << saved["error"].get_c_str();
    EXPECT_FALSE(barShown(app));
    EXPECT_EQ(readFile(outside), "bye\n");

    // ide_status lists the connected clients, and Output logged the connection.
    mcp::JsonReply status = client.call("ide_status");
    const json5::value clients = status["mcpClients"];
    bool sawSelf = false;
    for (std::size_t i = 0; i < json5::array_view(clients).size(); ++i) {
        if (clients[i]["pid"].get<unsigned long>() == ::GetCurrentProcessId()) {
            sawSelf = true;
            EXPECT_STREQ(clients[i]["process"].get_c_str(), "codetools_guitests.exe");
            EXPECT_GT(clients[i]["parentPid"].get<double>(), 0.0);
        }
    }
    EXPECT_TRUE(sawSelf);
    const std::string output = client.call("read_output")["text"].get_c_str();
    EXPECT_NE(output.find("mcp: connected #"), std::string::npos);
    EXPECT_NE(output.find("via " + self), std::string::npos) << "the connection line names the parent too";
}