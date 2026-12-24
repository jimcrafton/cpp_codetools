// GUI tests of the IDE's MCP safety (docs/ide-mcp-security.md §2, §3): a real codetools.exe serving its own test pipe
// (--mcp-pipe) with its own settings file (--settings), driven by an MCP client here and by SendInput on the request bar.

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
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

// A label's or button's text (getText reads editors only): the property comes as JSON.
std::string shownText(guitest::App& app, const std::string& name) {
    const std::string json = app.property(name, "text");
    std::string text;
    for (std::size_t i = 1; i + 1 < json.size(); ++i) {
        i += json[i] == '\\' ? 1 : 0;
        text += json[i];
    }
    return text;
}

bool barShown(guitest::App& app) {
    return app.property("mcpRequestBar", "visible") == "true";
}

std::string openFolder(guitest::McpClient& client) {
    return canonical(client.call("ide_status")["folder"].get_c_str());
}

// A call on a worker thread (it waits for the user), answered with `button` on the bar; `question` gets the bar's text.
// `alwaysShown` gets whether the bar offered "Always allow".
mcp::JsonReply callAnswering(guitest::App& app, const std::function<mcp::JsonReply()>& call, const std::string& button,
                             std::string* question = nullptr, bool* alwaysShown = nullptr) {
    std::future<mcp::JsonReply> reply = std::async(std::launch::async, call);
    if (!waitFor(std::chrono::seconds(10), [&app]() { return barShown(app); })) {
        ADD_FAILURE() << "the request bar did not show";
    } else {
        if (question != nullptr) {
            *question = app.property("mcpRequestText", "text");
        }
        if (alwaysShown != nullptr) {
            *alwaysShown = app.property("mcpAlwaysAllowButton", "visible") == "true";
        }
        app.click(button);
    }
    return reply.get();
}

std::string lower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// A process to attach to, killed at the end.
class Target {
public:
    Target() {
        STARTUPINFOW si{sizeof(si)};
        std::wstring command = L"ping.exe -n 120 127.0.0.1";
        if (::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &info_)) {
            ::CloseHandle(info_.hThread);
        }
    }
    ~Target() {
        if (info_.hProcess != nullptr) {
            ::TerminateProcess(info_.hProcess, 0);
            ::CloseHandle(info_.hProcess);
        }
    }
    unsigned long pid() const { return info_.dwProcessId; }
    void kill() {
        if (info_.hProcess != nullptr) {
            ::TerminateProcess(info_.hProcess, 0);
            ::WaitForSingleObject(info_.hProcess, 5000);
            ::CloseHandle(info_.hProcess);   // the last handle: the pid is free
            info_.hProcess = nullptr;
        }
    }

private:
    PROCESS_INFORMATION info_{};
};

mcp::JsonReply openAnswering(guitest::App& app, guitest::McpClient& client, const fs::path& folder, const std::string& button) {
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
    guitest::McpClient client(pipe);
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
    guitest::McpClient client(pipe);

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
    guitest::McpClient client(pipe);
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

TEST(CodetoolsMcpGui, ReadingAFileOutsideTheOpenFolderAsksTheUserFirst) {
    McpFolders folders;
    const fs::path inside = folders.first() / "inside.txt";
    const fs::path outside = folders.second() / "outside.txt";
    std::ofstream(inside, std::ios::binary) << "near\n";
    std::ofstream(outside, std::ios::binary) << "far away\n";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto read = [&client](const fs::path& file) { return client.call("read_document", R"({"path":)" + quoted(file.string()) + "}"); };

    mcp::JsonReply nearby = read(inside);
    EXPECT_TRUE(nearby["ok"].get_bool(false)) << nearby["error"].get_c_str();
    EXPECT_FALSE(barShown(app)) << "under the open folder: no question";

    std::string question;
    bool alwaysShown = false;
    mcp::JsonReply denied = callAnswering(app, [&read, outside]() { return read(outside); }, "mcpDenyButton", &question, &alwaysShown);
    EXPECT_NE(question.find("wants to read"), std::string::npos) << question;
    EXPECT_NE(question.find("outside.txt"), std::string::npos) << question;
    EXPECT_TRUE(alwaysShown);
    EXPECT_FALSE(denied["ok"].get_bool(true));
    EXPECT_NE(std::string(denied["error"].get_c_str()).find("declined"), std::string::npos) << denied["error"].get_c_str();

    mcp::JsonReply allowed = callAnswering(app, [&read, outside]() { return read(outside); }, "mcpAllowButton");
    EXPECT_TRUE(allowed["ok"].get_bool(false)) << allowed["error"].get_c_str();
    EXPECT_NE(mcp::toJsonText(allowed).find("far away"), std::string::npos) << mcp::toJsonText(allowed);

    // "Allow" covers that file until codetools closes, for opening it too.
    mcp::JsonReply opened = client.call("open_document", R"({"path":)" + quoted(outside.string()) + "}");
    EXPECT_TRUE(opened["ok"].get_bool(false)) << opened["error"].get_c_str();
    EXPECT_FALSE(barShown(app));
}

TEST(CodetoolsMcpGui, AlwaysAllowedReadsAreKeptInTheSessionAlongsideTheOtherAnswers) {
    McpFolders folders;
    const fs::path outside = folders.second() / "kept.txt";
    std::ofstream(outside, std::ios::binary) << "kept\n";
    // As an earlier run saved it: the approvals sit flat in the session file, next to the window and the folder.
    std::ofstream(folders.session(), std::ios::binary)
        << "{ folder: " << quoted(folders.first().string()) << ", width: 1200, mcpApprovedFolders: [" << quoted(folders.second().string())
        << "], mcpApprovedReads: [" << quoted(outside.string()) << "] }";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));

    mcp::JsonReply read = client.call("read_document", R"({"path":)" + quoted(outside.string()) + "}");
    EXPECT_TRUE(read["ok"].get_bool(false)) << read["error"].get_c_str();
    EXPECT_FALSE(barShown(app)) << "an always-allowed read is not asked again";
    mcp::JsonReply opened = client.call("open_folder", R"({"path":)" + quoted(folders.second().string()) + "}");
    EXPECT_TRUE(opened["ok"].get_bool(false)) << opened["error"].get_c_str();
    EXPECT_FALSE(barShown(app)) << "the older approvals still load";
}

TEST(CodetoolsMcpGui, AttachingTheDebuggerAsksEveryTimeAndNamesTheTarget) {
    McpFolders folders;
    Target target;
    ASSERT_NE(target.pid(), 0u);
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto attach = [&client, &target]() {
        return client.call("debug_attach", R"({"pid":)" + std::to_string(target.pid()) + "}");
    };

    std::string question;
    bool always = true;
    mcp::JsonReply denied = callAnswering(app, attach, "mcpDenyButton", &question, &always);
    EXPECT_NE(lower(question).find("ping.exe (pid " + std::to_string(target.pid()) + ")"), std::string::npos) << question;
    EXPECT_FALSE(always) << "nothing to remember: attach is asked every time";
    EXPECT_FALSE(denied["ok"].get_bool(true));
    EXPECT_NE(std::string(denied["error"].get_c_str()).find("declined"), std::string::npos) << denied["error"].get_c_str();
    EXPECT_STREQ(client.call("ide_status")["debugger"].get_c_str(), "idle");

    mcp::JsonReply allowed = callAnswering(app, attach, "mcpAllowButton");
    EXPECT_TRUE(allowed["ok"].get_bool(false)) << allowed["error"].get_c_str();
    EXPECT_STRNE(client.call("ide_status")["debugger"].get_c_str(), "idle");
    client.call("debug_stop", R"({"detach":true})");

    // Asked again: the earlier Allow is not remembered.
    mcp::JsonReply again = callAnswering(app, attach, "mcpDenyButton");
    EXPECT_FALSE(again["ok"].get_bool(true));

    // The process exits while the user is being asked: Allow then attaches nothing.
    const std::string before = client.call("ide_status")["debugger"].get_c_str();
    std::future<mcp::JsonReply> late = std::async(std::launch::async, attach);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&app]() { return barShown(app); }));
    target.kill();
    app.click("mcpAllowButton");
    mcp::JsonReply exited = late.get();
    EXPECT_FALSE(exited["ok"].get_bool(true));
    EXPECT_NE(std::string(exited["error"].get_c_str()).find("the process exited"), std::string::npos) << exited["error"].get_c_str();
    EXPECT_EQ(client.call("ide_status")["debugger"].get_c_str(), before) << "the debugger did not try";

    // No such process: refused without asking.
    mcp::JsonReply missing = client.call("debug_attach", R"({"pid":4294967291})");
    EXPECT_FALSE(missing["ok"].get_bool(true));
    EXPECT_NE(std::string(missing["error"].get_c_str()).find("no process"), std::string::npos) << missing["error"].get_c_str();
    EXPECT_FALSE(barShown(app));
}

TEST(CodetoolsMcpGui, ADumpOutsideTheOpenFolderAsksFirst) {
    McpFolders folders;
    const fs::path inside = folders.first() / "crash.dmp";
    const fs::path outside = folders.second() / "crash.dmp";
    std::ofstream(inside, std::ios::binary) << "not a dump";
    std::ofstream(outside, std::ios::binary) << "not a dump";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto open = [&client](const fs::path& dump) {
        return client.call("debug_open_dump", R"({"timeoutMs":5000,"path":)" + quoted(dump.string()) + "}");
    };
    const auto declined = [](const mcp::JsonReply& r) { return std::string(r["error"].get_c_str()).find("declined") != std::string::npos; };

    // Under the open folder: straight to the debugger (which refuses the fake dump).
    mcp::JsonReply inFolder = open(inside);
    EXPECT_FALSE(barShown(app));
    EXPECT_FALSE(declined(inFolder)) << inFolder["error"].get_c_str();

    std::string question;
    bool always = false;
    mcp::JsonReply denied = callAnswering(app, [&open, outside]() { return open(outside); }, "mcpDenyButton", &question, &always);
    EXPECT_NE(question.find("crash dump"), std::string::npos) << question;
    EXPECT_TRUE(always);
    EXPECT_TRUE(declined(denied)) << denied["error"].get_c_str();

    mcp::JsonReply allowed = callAnswering(app, [&open, outside]() { return open(outside); }, "mcpAllowButton");
    EXPECT_FALSE(declined(allowed)) << "allowed: the debugger had it (and refused the fake dump)";
    client.call("debug_stop");

    // Allowed to open is not allowed to change: editing that dump still asks.
    mcp::JsonReply edit = callAnswering(
        app, [&client, outside]() { return client.call("edit_document", R"({"line":1,"column":1,"newText":"x","path":)" + quoted(outside.string()) + "}"); },
        "mcpDenyButton");
    EXPECT_TRUE(declined(edit)) << edit["error"].get_c_str();

    // A relative path would open from the IDE's working directory: refused, without asking.
    mcp::JsonReply relative = client.call("debug_open_dump", R"({"path":"crash.dmp"})");
    EXPECT_FALSE(relative["ok"].get_bool(true));
    EXPECT_NE(std::string(relative["error"].get_c_str()).find("must be absolute"), std::string::npos) << relative["error"].get_c_str();
    EXPECT_FALSE(barShown(app));
}

TEST(CodetoolsMcpGui, ASymbolPathThatIsNotLocalAsksFirst) {
    McpFolders folders;
    const fs::path dump = folders.first() / "crash.dmp";
    std::ofstream(dump, std::ios::binary) << "not a dump";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const std::string exe = (folders.first() / "missing.exe").string();
    const auto launch = [&client, &exe](const std::string& symbols) {
        return client.call("debug_launch", R"({"timeoutMs":5000,"exe":)" + quoted(exe) + R"(,"symbolPath":)" + quoted(symbols) + "}");
    };
    const auto declined = [](const mcp::JsonReply& r) { return std::string(r["error"].get_c_str()).find("declined") != std::string::npos; };

    // A local cache and the Microsoft server: no question (the launch itself fails: there is no such exe).
    mcp::JsonReply local = launch("srv*C:\\symcache*https://msdl.microsoft.com/download/symbols");
    EXPECT_FALSE(barShown(app));
    EXPECT_FALSE(declined(local)) << local["error"].get_c_str();

    // A UNC path: asked, naming it; nothing to remember.
    std::string question;
    bool always = true;
    mcp::JsonReply unc = callAnswering(app, [&launch]() { return launch("\\\\symhost\\syms"); }, "mcpDenyButton", &question, &always);
    EXPECT_NE(question.find("symhost"), std::string::npos) << question;   // the automation reply escapes backslashes
    EXPECT_FALSE(always);
    EXPECT_TRUE(declined(unc)) << unc["error"].get_c_str();

    // Another server, on a dump that needs no question of its own.
    mcp::JsonReply server = callAnswering(
        app,
        [&client, &dump]() {
            return client.call("debug_open_dump", R"({"timeoutMs":5000,"symbolPath":"srv*C:\\symcache*https://symbols.example.com","path":)" +
                                                      quoted(dump.string()) + "}");
        },
        "mcpDenyButton", &question);
    EXPECT_NE(question.find("symbols.example.com"), std::string::npos) << question;
    EXPECT_TRUE(declined(server)) << server["error"].get_c_str();
}

TEST(CodetoolsMcpGui, DiscardingEditsThatDidNotComeFromMcpAsksFirst) {
    McpFolders folders;
    const fs::path file = folders.first() / "a.cpp";
    std::ofstream(file, std::ios::binary) << "int main() { return 0; }\n";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const std::string path = R"({"path":)" + quoted(file.string());
    const auto close = [&client, &path]() { return client.call("close_document", path + R"(,"discard":true})"); };
    const auto mcpEdit = [&client, &path](const std::string& from, const std::string& to) {
        return client.call("edit_document", path + R"(,"oldText":)" + quoted(from) + R"(,"newText":)" + quoted(to) + "}");
    };

    // Only MCP's own edits: discarded without asking.
    ASSERT_TRUE(mcpEdit("return 0", "return 1")["ok"].get_bool(false));
    ASSERT_TRUE(mcpEdit("return 1", "return 2")["ok"].get_bool(false));
    mcp::JsonReply quiet = close();
    EXPECT_TRUE(quiet["ok"].get_bool(false)) << quiet["error"].get_c_str();
    EXPECT_FALSE(barShown(app));

    // The user types: asked.
    ASSERT_TRUE(client.call("open_document", path + "}")["ok"].get_bool(false));
    app.click("cppEditorText");
    app.type(L"// mine\n");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&client, &path]() { return client.call("open_document", path + "}")["dirty"].get_bool(false); }));
    std::string question;
    bool always = true;
    mcp::JsonReply denied = callAnswering(app, close, "mcpDenyButton", &question, &always);
    EXPECT_NE(question.find("did not come from MCP"), std::string::npos) << question;
    EXPECT_FALSE(always);
    EXPECT_NE(std::string(denied["error"].get_c_str()).find("declined"), std::string::npos) << denied["error"].get_c_str();
    EXPECT_TRUE(client.call("open_document", path + "}")["dirty"].get_bool(false)) << "still open with the edits";

    // An MCP edit on top of the user's doesn't make them MCP's: still asked.
    ASSERT_TRUE(mcpEdit("return 0", "return 3")["ok"].get_bool(false));
    mcp::JsonReply allowed = callAnswering(app, close, "mcpAllowButton");
    EXPECT_TRUE(allowed["ok"].get_bool(false)) << allowed["error"].get_c_str();
    EXPECT_EQ(readFile(file), "int main() { return 0; }\n") << "discarded, not saved";
}

// docs/ide-mcp-security.md §2: a path on a share is refused at the top of the IDE's call(), before any tool, question or
// helper touches it (opening it would send the user's sign-in to that host). Dumps keep their question.
TEST(CodetoolsMcpGui, APathOnAShareIsRefusedBeforeAnythingTouchesIt) {
    McpFolders folders;
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&client, &folders]() { return openFolder(client) == canonical(folders.first().string()); }));
    const std::string share = "\\\\127.0.0.1\\x";
    const std::string file = quoted(share + "\\a.cpp");
    const std::string exe = quoted((folders.first() / "missing.exe").string());
    const std::pair<const char*, std::string> calls[] = {
        {"open_folder", "{\"path\":" + quoted(share) + "}"},
        {"open_document", "{\"path\":" + file + "}"},
        {"read_document", "{\"path\":" + file + "}"},
        {"edit_document", "{\"path\":" + file + ",\"line\":1,\"column\":1,\"newText\":\"x\"}"},
        {"save_document", "{\"path\":" + file + "}"},
        {"close_document", "{\"path\":" + file + ",\"discard\":true}"},
        {"cmake_add_source", "{\"target\":\"t\",\"path\":" + file + "}"},
        {"cmake_remove_source", "{\"target\":\"t\",\"path\":" + file + "}"},
        {"debug_launch", "{\"timeoutMs\":5000,\"exe\":" + quoted(share + "\\a.exe") + "}"},
        {"debug_launch", "{\"timeoutMs\":5000,\"exe\":" + exe + ",\"cwd\":" + quoted(share) + "}"},
        {"debug_source", "{\"file\":" + file + "}"},
        {"debug_set_breakpoint", "{\"file\":" + file + ",\"line\":3}"},
        {"debug_run_to", "{\"timeoutMs\":5000,\"file\":" + file + ",\"line\":3}"},
    };
    for (const auto& [tool, args] : calls) {
        const mcp::JsonReply r = client.call(tool, args);
        const std::string error = r["error"].is_string() ? r["error"].get_c_str() : "";
        EXPECT_FALSE(r["ok"].get_bool(true)) << tool << " " << args;
        // Only the gate says this: the tool itself never ran.
        EXPECT_NE(error.find("is on a network share"), std::string::npos) << tool << ": " << error;
        EXPECT_FALSE(barShown(app)) << tool;
    }
    EXPECT_EQ(openFolder(client), canonical(folders.first().string()));
    EXPECT_EQ(json5::array_view(client.call("list_documents")["documents"]).size(), 0u) << "nothing was opened";
    EXPECT_EQ(std::string(client.call("debug_status")["state"].get_c_str()), "idle");

    // A dump on a share is still the user's call: asked, naming the share.
    std::string question;
    const mcp::JsonReply dump = callAnswering(
        app, [&client, &share]() { return client.call("debug_open_dump", R"({"timeoutMs":5000,"path":)" + quoted(share + "\\crash.dmp") + "}"); },
        "mcpDenyButton", &question);
    EXPECT_NE(question.find("network share"), std::string::npos) << question;
    EXPECT_NE(std::string(dump["error"].get_c_str()).find("declined"), std::string::npos) << dump["error"].get_c_str();
}

// The build, CMake and class tools on a real project (PY-2 moved them onto ide/hosts): what they answer, over the pipe.
TEST(CodetoolsMcpGui, ConfiguresEditsAndBuildsAProject) {
    McpFolders folders;
    const auto write = [&folders](const std::string& name, const std::string& text) { std::ofstream(folders.first() / name, std::ios::binary) << text; };
    write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write("main.cpp", "class Shape { public: int sides_ = 0; };\nint main() { return Shape().sides_; }\n");
    write("extra.cpp", "int extra() { return nothing; }\n");
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    const std::string extra = quoted((folders.first() / "extra.cpp").string());
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };
    const auto has = [&text](const mcp::JsonReply& reply, const std::string& part) {
        EXPECT_NE(text(reply).find(part), std::string::npos) << part << "\n" << text(reply);
    };

    has(client.call("cmake_target", R"({"target":"tiny"})"), "no CMake model yet for ninja-debug");
    has(client.call("build_run", R"({"action":"configure"})"), "action must be build, rebuild or clean");
    has(client.call("build_configure", R"({"preset":"nope"})"), "no preset nope (there are: ninja-debug");
    mcp::JsonReply configured = client.call("build_configure");
    ASSERT_TRUE(configured["succeeded"].get_bool(false)) << text(configured);
    has(configured, "\"action\":\"Configure\"");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return text(client.call("build_presets")).find("\"name\":\"tiny\"") != std::string::npos; }));
    mcp::JsonReply presets = client.call("build_presets");
    for (const char* part : {"\"kind\":\"cmake\"", "\"selected\":\"ninja-debug\"", "\"generator\":\"Ninja\"", "\"type\":\"executable\""}) {
        has(presets, part);
    }

    mcp::JsonReply dry = client.call("cmake_add_source", R"({"target":"tiny","dryRun":true,"path":)" + extra + "}");
    EXPECT_FALSE(dry["applied"].get_bool(true)) << text(dry);
    has(dry, "\"added\":[\"add_executable(tiny main.cpp");
    mcp::JsonReply added = client.call("cmake_add_source", R"({"target":"tiny","path":)" + extra + "}");
    EXPECT_TRUE(added["applied"].get_bool(false)) << text(added);
    has(added, "\"configure\":\"started");
    EXPECT_NE(readFile(folders.first() / "CMakeLists.txt").find("extra.cpp"), std::string::npos);
    EXPECT_TRUE(client.call("build_status", R"({"waitSeconds":60})")["succeeded"].get_bool(false));
    has(client.call("cmake_target", R"({"target":"tiny"})"), "extra.cpp");

    mcp::JsonReply built = client.call("build_run");
    EXPECT_TRUE(built["ok"].get_bool(false));
    EXPECT_FALSE(built["succeeded"].get_bool(true)) << text(built);
    has(built, "\"code\":\"C2065\"");
    has(client.call("list_problems"), "nothing");
    has(client.call("build_output", R"({"maxLines":1})"), "\"skippedLines\":");
    has(client.call("build_cancel"), "\"wasRunning\":false");

    ASSERT_TRUE(waitFor(std::chrono::seconds(60), [&]() { return text(client.call("class_find", R"({"filter":"Shape"})")).find("main.cpp") != std::string::npos; }));
    has(client.call("class_info", R"({"class":"Shape"})"), "sides_");
    has(client.call("class_info", R"({"class":"Nope"})"), "\"ok\":false");
    mcp::JsonReply edited = client.call("class_edit", R"({"operations":[{"op":"rename","class":"Shape","member":"sides_","name":"edges_"}]})");
    EXPECT_TRUE(edited["ok"].get_bool(false)) << text(edited);
    has(edited, "\"undo\":\"Claude: ");
    has(client.call("read_document", R"({"path":)" + quoted((folders.first() / "main.cpp").string()) + "}"), "Shape().edges_");
    has(client.call("class_edit"), "must be a non-empty array");
}

// NP-4: new_file and add_target write under the open folder only and need no question, but a target's own does.
TEST(CodetoolsMcpGui, CreatesFilesAndTargetsInTheProject) {
    McpFolders folders;
    folders.writeSettings("{ mcp: { policy: \"full\" } }");
    const auto write = [&folders](const std::string& name, const std::string& text) { std::ofstream(folders.first() / name, std::ios::binary) << text; };
    write("CMakePresets.json", R"({"version": 3, "configurePresets": [
  {"name": "ninja-debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"}}]}
)");
    write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_executable(tiny main.cpp)\n");
    write("main.cpp", "int main() { return 0; }\n");
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };
    const auto refused = [&](const std::string& tool, const std::string& args, const std::string& why) {
        mcp::JsonReply reply = client.call(tool, args);
        EXPECT_FALSE(reply["ok"].get_bool(true)) << tool << args;
        EXPECT_NE(text(reply).find(why), std::string::npos) << why << "\n" << text(reply);
        EXPECT_FALSE(barShown(app)) << tool << args;
    };
    ASSERT_TRUE(client.call("build_configure")["succeeded"].get_bool(false));
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return text(client.call("build_presets")).find("\"name\":\"tiny\"") != std::string::npos; }));

    refused("edit_document", R"({"path":)" + quoted((folders.first() / "part.cpp").string()) + R"(,"oldText":"a","newText":"b"})", "new_file creates one");
    refused("new_file", R"({"path":)" + quoted((folders.second() / "part.cpp").string()) + "}", "under the open folder only");
    refused("new_file", R"({"path":"..\\second\\part.cpp"})", "under the open folder only");
    refused("new_file", R"({"path":"main.cpp"})", "already");
    refused("new_file", R"({"path":"nul.cpp"})", "error");
    EXPECT_FALSE(fs::exists(folders.first() / "part.cpp") || fs::exists(folders.second() / "part.cpp"));

    mcp::JsonReply dry = client.call("new_file", R"({"path":"part.cpp","addToTarget":"auto","dryRun":true})");
    EXPECT_FALSE(dry["applied"].get_bool(true)) << text(dry);
    EXPECT_STREQ(dry["target"].get_c_str(), "tiny");
    EXPECT_FALSE(fs::exists(folders.first() / "part.cpp"));
    mcp::JsonReply made = client.call("new_file", R"({"path":"part.cpp","addToTarget":"auto"})");
    EXPECT_TRUE(made["applied"].get_bool(false)) << text(made);
    EXPECT_NE(text(made).find("\"configure\":\"started"), std::string::npos) << text(made);
    EXPECT_TRUE(fs::exists(folders.first() / "part.cpp"));
    EXPECT_NE(readFile(folders.first() / "CMakeLists.txt").find("part.cpp"), std::string::npos);
    EXPECT_NE(text(client.call("list_documents")).find("part.cpp"), std::string::npos) << "opened";
    EXPECT_NE(shownText(app, "statusMessage").find("Created part.cpp, added to tiny"), std::string::npos) << shownText(app, "statusMessage");
    EXPECT_TRUE(client.call("build_status", R"({"waitSeconds":60})")["succeeded"].get_bool(false));

    refused("add_target", R"({"kind":"static","name":"util","folder":)" + quoted(folders.second().string()) + "}", "under the open folder only");
    refused("add_target", R"({"kind":"static","name":"util","sources":[)" + quoted((folders.second() / "x.cpp").string()) + "]}", "under the open folder only");
    refused("add_target", R"({"kind":"program","name":"util"})", "executable");
    mcp::JsonReply added = client.call("add_target", R"({"kind":"static","name":"util","sources":["one.cpp","two.cpp"]})");
    EXPECT_TRUE(added["applied"].get_bool(false)) << text(added);
    EXPECT_TRUE(client.call("build_status", R"({"waitSeconds":60})")["succeeded"].get_bool(false));

    // GoogleTest's download is the user's to allow, at the full policy too.
    const std::string tests = R"({"kind":"googletest","name":"tiny_tests")";
    mcp::JsonReply planned = client.call("add_target", tests + R"(,"dryRun":true})");
    EXPECT_STRNE(planned["question"].get_c_str(""), "") << text(planned);
    std::string question;
    bool always = true;
    std::future<mcp::JsonReply> asked = std::async(std::launch::async, [&]() { return client.call("add_target", tests + "}"); });
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return barShown(app); }));
    question = app.property("mcpRequestFilesText", "text");
    always = app.property("mcpAlwaysAllowButton", "visible") == "true";
    if (const char* shot = std::getenv("CODETOOLS_TEST_SCREENSHOT")) {
        app.ask("{\"cmd\":\"screenshot\",\"name\":\"rootview\",\"path\":" + quoted(std::string(shot) + ".target.bmp") + "}");
    }
    app.click("mcpDenyButton");
    mcp::JsonReply denied = asked.get();
    EXPECT_FALSE(denied["ok"].get_bool(true)) << text(denied);
    EXPECT_NE(question.find("downloads GoogleTest"), std::string::npos) << question;
    EXPECT_FALSE(always);
    EXPECT_FALSE(fs::exists(folders.first() / "tiny_tests"));
    EXPECT_EQ(readFile(folders.first() / "CMakeLists.txt").find("tiny_tests"), std::string::npos);
}

// NP-4: a new project is asked about every time, the full policy included; allowed, it takes over the window.
TEST(CodetoolsMcpGui, ANewProjectAlwaysAsksAndOpensInTheWindow) {
    McpFolders folders;
    folders.writeSettings("{ mcp: { policy: \"full\" } }");
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };
    EXPECT_NE(text(client.call("project_templates")).find("\"id\":\"console\""), std::string::npos);
    const auto make = [&](const std::string& name) {
        return client.call("new_project", R"({"template":"console","options":{"tests":false},"name":)" + quoted(name) + R"(,"folder":)" + quoted(folders.second().string()) + "}");
    };
    mcp::JsonReply bad = make("a/b");
    EXPECT_FALSE(bad["ok"].get_bool(true)) << text(bad);
    EXPECT_FALSE(barShown(app));

    std::string question;
    std::string files;
    bool always = true;
    std::future<mcp::JsonReply> asked = std::async(std::launch::async, [&]() { return make("shapes"); });
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return barShown(app); }));
    question = shownText(app, "mcpRequestText");
    files = app.property("mcpRequestFilesText", "text");
    always = app.property("mcpAlwaysAllowButton", "visible") == "true";
    if (const char* shot = std::getenv("CODETOOLS_TEST_SCREENSHOT")) {
        app.ask("{\"cmd\":\"screenshot\",\"name\":\"rootview\",\"path\":" + quoted(shot) + "}");
    }
    app.click("mcpDenyButton");
    mcp::JsonReply denied = asked.get();
    EXPECT_FALSE(denied["ok"].get_bool(true)) << text(denied);
    for (const char* part : {"Console app", "shapes", "Asked every time"}) {
        EXPECT_NE(question.find(part), std::string::npos) << part << "\n" << question;
    }
    for (const char* part : {"second", "instead of the open folder", "runs CMake", "src/main.cpp"}) {
        EXPECT_NE(files.find(part), std::string::npos) << part << "\n" << files;
    }
    EXPECT_FALSE(always) << "nothing to remember";
    EXPECT_FALSE(fs::exists(folders.second() / "shapes"));
    EXPECT_EQ(openFolder(client), canonical(folders.first().string()));

    mcp::JsonReply made = callAnswering(app, [&]() { return make("shapes"); }, "mcpAllowButton");
    EXPECT_TRUE(made["applied"].get_bool(false)) << text(made);
    EXPECT_TRUE(fs::exists(folders.second() / "shapes" / "src" / "main.cpp"));
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical((folders.second() / "shapes").string()); }));
    EXPECT_TRUE(client.call("build_status", R"({"waitSeconds":60})")["succeeded"].get_bool(false));
    mcp::JsonReply again = callAnswering(app, [&]() { return make("other"); }, "mcpDenyButton");
    EXPECT_FALSE(again["ok"].get_bool(true)) << "asked again: " << text(again);
}

// The files a script can import are part of what the user allows: the ones changed over MCP are on the bar, and one that changes
// before the answer stops the run.
TEST(CodetoolsMcpGui, AScriptsHelpersAreNamedAndCannotChangeUnderTheQuestion) {
    McpFolders folders;
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    const fs::path scripts = folders.first() / ".codetools" / "scripts";
    fs::create_directories(scripts);
    write(scripts / "run.py", "import _util\nprint(_util.value)\n");
    write(scripts / "_util.py", "value = 'old'\n");
    write(scripts / "_quiet.py", "value = 0\n");
    for (int i = 0; i < 5; ++i) {
        write(scripts / ("many" + std::to_string(i) + ".py"), "value = 0\n");
    }
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };
    const auto run = [&]() { return client.call("run_script", "{\"path\":" + quoted((scripts / "run.py").string()) + "}"); };
    guitest::McpClient editor(pipe);   // a client makes one call at a time, and `client` waits for the answer
    const auto edit = [&](const std::string& file, const std::string& from, const std::string& to) {
        mcp::JsonReply reply = editor.call("edit_document", "{\"path\":" + quoted((scripts / file).string()) + ",\"oldText\":" + quoted(from) +
                                                                ",\"newText\":" + quoted(to) + "}");
        EXPECT_FALSE(reply["error"].is_string()) << text(reply);
    };
    const auto rowShown = [&]() { return app.property("mcpRequestFiles", "visible") == "true"; };
    const auto ask = [&]() {
        std::future<mcp::JsonReply> pending = std::async(std::launch::async, run);
        EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return barShown(app); }));
        return pending;
    };

    std::future<mcp::JsonReply> pending = ask();
    EXPECT_FALSE(rowShown()) << "nothing changed over MCP yet";
    app.click("mcpAllowButton");
    mcp::JsonReply first = pending.get();
    EXPECT_STREQ(first["output"].get_c_str(), "old\n") << text(first);

    // Edited, not saved: named, and a click shows it. The saved text is what runs.
    edit("_util.py", "'old'", "'new'");
    pending = ask();
    EXPECT_TRUE(rowShown());
    EXPECT_EQ(shownText(app, "mcpRequestFile0"), "_util.py (unsaved edits)");
    EXPECT_EQ(app.property("mcpRequestFile1", "visible"), "false");
    app.click("mcpRequestFile0");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.textOf("cppEditorText").find("'new'") != std::string::npos; }));
    EXPECT_TRUE(barShown(app)) << "still asking";
    app.click("mcpDenyButton");
    EXPECT_FALSE(pending.get()["ok"].get_bool(true));
    EXPECT_FALSE(rowShown());

    // Saved: still named, for the session.
    client.call("save_document", "{\"path\":" + quoted((scripts / "_util.py").string()) + "}");
    pending = ask();
    EXPECT_EQ(shownText(app, "mcpRequestFile0"), "_util.py");
    app.click("mcpAllowButton");
    mcp::JsonReply second = pending.get();
    EXPECT_STREQ(second["output"].get_c_str(), "new\n") << text(second);

    // Changed between the question and the answer, on disk or over MCP: not run.
    for (const bool onDisk : {true, false}) {
        pending = ask();
        if (onDisk) {
            write(scripts / "_quiet.py", "value = 1\n");
        } else {
            edit("_util.py", "'new'", "'swapped'");
        }
        app.click("mcpAllowButton");
        mcp::JsonReply refused = pending.get();
        EXPECT_FALSE(refused["ok"].get_bool(true)) << text(refused);
        EXPECT_NE(text(refused).find("changed while the user was being asked"), std::string::npos) << text(refused);
        EXPECT_NE(text(refused).find(onDisk ? "_quiet.py" : "_util.py"), std::string::npos) << text(refused);
    }

    // Many: the first few and a count.
    for (int i = 0; i < 5; ++i) {
        edit("many" + std::to_string(i) + ".py", "0", "1");
    }
    pending = ask();
    EXPECT_NE(shownText(app, "mcpRequestFilesText").find("6 files"), std::string::npos) << shownText(app, "mcpRequestFilesText");
    EXPECT_EQ(app.property("mcpRequestFile3", "visible"), "true");
    EXPECT_NE(shownText(app, "mcpRequestFilesMore").find("and 2 more"), std::string::npos) << shownText(app, "mcpRequestFilesMore");
    app.click("mcpDenyButton");
    pending.get();
}

// An allowed run's event handlers end with it.
TEST(CodetoolsMcpGui, AScriptsHandlersGoWhenItsRunEnds) {
    McpFolders folders;
    const fs::path script = folders.first() / "watch.py";
    std::ofstream(script, std::ios::binary) << "import codetools\ncodetools.on('file_saved', print)\nprint([h.source for h in codetools.handlers()])\n";
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    mcp::JsonReply ran = callAnswering(app, [&]() { return client.call("run_script", "{\"path\":" + quoted(script.string()) + "}"); }, "mcpAllowButton");
    EXPECT_STREQ(ran["output"].get_c_str(), "['run_script']\n") << mcp::toJsonText(ran);
    app.chooseMenuItem("menuBar", "View", "Python Console");
    EXPECT_EQ(shownText(app, "pythonConsoleHandlers"), "Handlers");
}

// PY-3: run_script runs what the user was shown, once they allow that very run, at the "full" policy too.
TEST(CodetoolsMcpGui, AScriptRunsOnlyWhenTheUserAllowsThatRun) {
    McpFolders folders;
    folders.writeSettings("{ mcp: { policy: \"full\" } }");
    const auto write = [](const fs::path& path, const std::string& text) { std::ofstream(path, std::ios::binary) << text; };
    const fs::path script = folders.first() / "tool.py";
    const fs::path mark = folders.first() / "mark.txt";
    write(script, "import codetools, sys\nopen(r'" + mark.string() + "', 'a').write('ran\\n')\nprint('hello', args)\n");
    write(folders.first() / "slow.py", "import codetools, time\nprint('begun')\nwhile True: time.sleep(0.02)\n");
    write(folders.first() / "notes.txt", "not a script\n");
    write(folders.second() / "other.py", "print('outside')\n");
    const std::string pipe = pipeName();
    guitest::App app = launchServing(folders, pipe);
    guitest::McpClient client(pipe);
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return openFolder(client) == canonical(folders.first().string()); }));
    const auto call = [&](const fs::path& path, const std::string& more = {}) {
        return client.call("run_script", "{\"path\":" + quoted(path.string()) + more + "}");
    };
    const auto text = [](const mcp::JsonReply& reply) { return mcp::toJsonText(reply); };

    std::string question;
    bool always = true;
    mcp::JsonReply denied = callAnswering(app, [&]() { return call(script); }, "mcpDenyButton", &question, &always);
    EXPECT_FALSE(denied["ok"].get_bool(true)) << text(denied);
    EXPECT_FALSE(fs::exists(mark)) << "denied: not run";
    EXPECT_NE(question.find("wants to run the Python script"), std::string::npos) << question;
    EXPECT_NE(question.find("tool.py"), std::string::npos) << question;
    EXPECT_FALSE(always) << "nothing to remember: asked every time";
    EXPECT_NE(app.textOf("cppEditorText").find("print('hello', args)"), std::string::npos) << "shown to the user";

    mcp::JsonReply ran = callAnswering(app, [&]() { return call(script, R"(,"args":["--fast","b"])"); }, "mcpAllowButton", &question);
    EXPECT_TRUE(ran["succeeded"].get_bool(false)) << text(ran);
    EXPECT_STREQ(ran["output"].get_c_str(), "hello ['--fast', 'b']\n");
    EXPECT_NE(question.find("--fast"), std::string::npos) << "the arguments are in the question: " << question;
    EXPECT_TRUE(fs::exists(mark));
    // Allowed once is not allowed twice.
    mcp::JsonReply again = callAnswering(app, [&]() { return call(script); }, "mcpDenyButton");
    EXPECT_FALSE(again["ok"].get_bool(true)) << text(again);

    // Changed on disk while the question is up: what the user read is not what would run.
    fs::remove(mark);
    std::future<mcp::JsonReply> pending = std::async(std::launch::async, [&]() { return call(script); });
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return barShown(app); }));
    write(script, "open(r'" + mark.string() + "', 'a').write('swapped')\n");
    app.click("mcpAllowButton");
    mcp::JsonReply swapped = pending.get();
    EXPECT_FALSE(swapped["ok"].get_bool(true)) << text(swapped);
    EXPECT_NE(text(swapped).find("changed while the user was being asked"), std::string::npos) << text(swapped);
    EXPECT_FALSE(fs::exists(mark));

    // Refused without a question.
    for (const fs::path& path : {folders.second() / "other.py", folders.first() / "notes.txt", folders.first() / "missing.py"}) {
        mcp::JsonReply refused = call(path);
        EXPECT_FALSE(refused["ok"].get_bool(true)) << path;
        EXPECT_FALSE(barShown(app)) << path;
    }
    // No way round it: the user's own command, though the policy is full.
    mcp::JsonReply command = client.call("run_command", R"({"id":"script.runActive"})");
    EXPECT_NE(text(command).find("only the user may run script.runActive"), std::string::npos) << text(command);

    mcp::JsonReply slow = callAnswering(app, [&]() { return call(folders.first() / "slow.py", R"(,"waitSeconds":1)"); }, "mcpAllowButton");
    EXPECT_TRUE(slow["running"].get_bool(false)) << text(slow);
    EXPECT_STREQ(slow["output"].get_c_str(), "begun\n");
    EXPECT_NE(text(call(script)).find("already running"), std::string::npos);
    EXPECT_TRUE(client.call("script_cancel")["wasRunning"].get_bool(false));
    mcp::JsonReply ended = client.call("script_status", R"({"waitSeconds":10})");
    EXPECT_FALSE(ended["running"].get_bool(true)) << text(ended);
    EXPECT_TRUE(ended["cancelled"].get_bool(false)) << text(ended);
}
