// git (docs/feature-roadmap.md 35): the explorer's letters, the editor's change bars, the Changes panel, branches, and what the
// automatic calls never run. GitMcp needs no mouse or keyboard: the git_* tools over the IDE's MCP pipe.
// Run directly:  <build>\guitest\codetools_guitests.exe --gtest_filter=Git*

// Before GuiDriver.h: its windows.h defines max(), which json5 cannot take.
#include <mcp/json.h>
#include <mcp/pipe.h>

#include "GuiDriver.h"
#include "McpTestClient.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

const char* const kCommitted =
    "int one() { return 1; }\n"
    "int two() { return 2; }\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "int three() { return 3; }\n"
    "int four() { return 4; }\n";
const char* const kChanged =
    "int one() { return 100; }\n"
    "int two() { return 2; }\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "int three() { return 3; }\n"
    "int four() { return 4; }\n"
    "int five() { return 5; }\n";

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

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string json(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        out += c == '\\' || c == '"' ? std::string("\\") + c : std::string(1, c);
    }
    return out + "\"";
}

std::string text(const mcp::JsonReply& reply) {
    return mcp::toJsonText(reply);
}

bool has(const std::string& all, const std::string& part) {
    return all.find(part) != std::string::npos;
}

// A repository with one commit: a.cpp and b.cpp.
class Repo {
public:
    Repo() {
        root_ = fs::canonical(fs::temp_directory_path()) / ("codetools_git_" + std::to_string(::GetTickCount64()));
        fs::create_directories(project());
        std::ofstream(root_ / "settings.json5", std::ios::binary) << "{ mcp: { policy: \"standard\" } }";
        git("init -q -b main");
        git("config user.name Tester");
        git("config user.email tester@example.invalid");
        git("config core.autocrlf false");
        git("config commit.gpgSign false");
        write("a.cpp", kCommitted);
        write("b.cpp", "int b;\n");
        git("add -A");
        git("commit -q -m First");
    }
    ~Repo() {
        std::error_code ignored;
        // git's objects are read-only, which remove_all stops at.
        for (fs::recursive_directory_iterator it(root_, ignored), end; !ignored && it != end; it.increment(ignored)) {
            std::error_code one;
            fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, one);
        }
        fs::remove_all(root_, ignored);
    }

    fs::path root() const { return root_; }
    fs::path project() const { return root_ / "project"; }
    fs::path file(const std::string& name) const { return project() / name; }
    void write(const std::string& name, const std::string& text) const { std::ofstream(project() / name, std::ios::binary) << text; }

    // What git prints, for the test's own checks.
    std::string git(const std::string& arguments) const {
        std::string out;
        FILE* pipe = ::_popen(("git -C \"" + project().string() + "\" " + arguments + " 2>&1").c_str(), "rb");
        if (pipe != nullptr) {
            char buffer[4096];
            for (std::size_t got = 0; (got = std::fread(buffer, 1, sizeof(buffer), pipe)) > 0;) {
                out.append(buffer, got);
            }
            ::_pclose(pipe);
        }
        return out;
    }

    std::vector<std::string> arguments(const std::string& pipe = {}) const {
        std::vector<std::string> out{ project().string(), "--session", (root_ / "session.json5").string(), "--settings",
                                      (root_ / "settings.json5").string() };
        if (pipe.empty()) {
            out.push_back("--no-mcp");
        } else {
            out.push_back("--mcp-pipe");
            out.push_back(pipe);
        }
        return out;
    }

private:
    fs::path root_;
};

std::string pipeName() {
    return "\\\\.\\pipe\\codetools-guitest-git-" + std::to_string(::GetCurrentProcessId()) + "-" + std::to_string(::GetTickCount64());
}

// The status once git has been read, with `part` in it.
bool statusHas(guitest::McpClient& client, const std::string& part, std::string& seen) {
    return waitFor(std::chrono::seconds(30), [&]() {
        seen = text(client.call("git_status"));
        return has(seen, part);
    });
}

std::string state(guitest::App& app) {
    std::string out = "status: " + app.property("statusMessage", "text") + "\noutput: " + app.textOf("outputText") + "\n";
    for (const std::string& row : app.tree("explorerTree").rowTexts()) {
        out += "  " + row + "\n";
    }
    for (const char* view : { "cppEditorText", "changesPanelView" }) {
        try {
            for (const guitest::DrawnItem& item : app.items(view)) {
                out += std::string("  ") + view + " " + item.kind + ": " + item.text + " " + item.detail + (item.selected ? " *" : "") + "\n";
            }
        } catch (const std::exception&) {
        }
    }
    return out;
}

bool rowShown(guitest::App& app, const std::string& row) {
    return waitFor(std::chrono::seconds(20), [&]() {
        for (const std::string& text : app.tree("explorerTree").rowTexts()) {
            if (text == row) {
                return true;
            }
        }
        return false;
    });
}

void open(guitest::App& app, const std::string& name, const std::string& contains) {
    app.clickSegment("explorerModes", 0);   // Files
    if (!waitFor(std::chrono::seconds(20), [&]() { app.findRow("explorerTree", name); return true; })) {
        throw std::runtime_error("no row " + name);
    }
    app.doubleClickRow("explorerTree", name);
    if (!waitFor(std::chrono::seconds(20), [&]() { return has(app.textOf("cppEditorText"), contains); })) {
        throw std::runtime_error(name + " didn't open");
    }
    ::Sleep(500);
}

// "changed 1 1, added 12 1": the bars, with their first line and how many.
std::string bars(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items("cppEditorText")) {
        out += (out.empty() ? "" : ", ") + item.kind + " " + item.text + " " + item.detail;
    }
    return out;
}

bool barsAre(guitest::App& app, const std::string& expected) {
    return waitFor(std::chrono::seconds(15), [&]() { return bars(app) == expected; });
}

// "staged a.cpp modified, unstaged b.cpp modified"
std::string changes(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items("changesPanelView")) {
        if (item.kind != "heading") {
            out += (out.empty() ? "" : ", ") + item.kind + " " + item.text + " " + item.detail;
        }
    }
    return out;
}

bool changesAre(guitest::App& app, const std::string& expected) {
    return waitFor(std::chrono::seconds(20), [&]() { return changes(app) == expected; });
}

void clickChange(guitest::App& app, const std::string& kind, const std::string& file) {
    for (const guitest::DrawnItem& item : app.items("changesPanelView")) {
        if (item.kind == kind && item.text == file) {
            app.clickAt(item.center());
            return;
        }
    }
    throw std::runtime_error("no " + kind + " " + file + " in the Changes panel");
}

bool enabled(guitest::App& app, const std::string& name) {
    return waitFor(std::chrono::seconds(10), [&]() { return app.find(name).enabled; });
}

bool boxSays(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(10), [&]() { return has(app.messageBoxText(), part); });
}

}  // namespace

TEST(GitMcp, ReadsStatusDiffLogAndBlameOfTheOpenFolderOnly) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    repo.write("new file.txt", "x\n");
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, repo.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string seen;
    ASSERT_TRUE(statusHas(client, "\"branch\":\"main\"", seen)) << seen;
    EXPECT_TRUE(has(seen, R"("path":"a.cpp","state":"modified","staged":false,"unstaged":true)")) << seen;
    EXPECT_TRUE(has(seen, R"("path":"new file.txt","state":"untracked")")) << seen;
    EXPECT_TRUE(has(seen, "\"count\":2")) << seen;

    const std::string diff = text(client.call("git_diff", R"({"path":"a.cpp"})"));
    EXPECT_TRUE(has(diff, "+int one() { return 100; }")) << diff;
    EXPECT_FALSE(has(text(client.call("git_diff", R"({"staged":true})")), "+int"));
    const std::string log = text(client.call("git_log"));
    EXPECT_TRUE(has(log, "\"subject\":\"First\"")) << log;
    const std::string blame = text(client.call("git_blame", R"({"path":"a.cpp","line":2})"));
    EXPECT_TRUE(has(blame, "\"author\":\"Tester\"") && has(blame, "\"summary\":\"First\"")) << blame;
    const std::string changed = text(client.call("git_blame", R"({"path":"a.cpp","line":1})"));
    EXPECT_TRUE(has(changed, "\"committed\":false")) << changed;

    // Outside the folder, and what only the user does.
    const std::string outside = text(client.call("git_diff", "{\"path\":" + json((repo.root() / "settings.json5").string()) + "}"));
    EXPECT_TRUE(has(outside, "\"ok\":false") && has(outside, "not a file in the open folder")) << outside;
    const std::string option = text(client.call("git_log", R"({"path":"--output=x"})"));
    EXPECT_FALSE(fs::exists(repo.file("x"))) << option;
    const std::string tools = client.toolNames();
    for (const char* tool : { "git_push", "git_pull", "git_fetch", "git_switch" }) {
        EXPECT_FALSE(has(tools, std::string(",") + tool + ",")) << tool;
    }
    const std::string push = text(client.call("run_command", R"({"id":"git.push"})"));
    EXPECT_TRUE(has(push, "\"ok\":false")) << push;
    // Nothing is staged: refused before anybody is asked.
    const std::string commit = text(client.call("git_commit", R"({"message":"No"})"));
    EXPECT_TRUE(has(commit, "nothing is staged")) << commit;
}

// Every program a repository's own config can name for a read writes a marker. The test's own `git status` proves they would run.
TEST(GitMcp, TheIdesOwnCallsNeverRunAProgramTheRepositoryNames) {
    Repo repo;
    const auto program = [&repo](const std::string& name) {
        const fs::path script = repo.root() / (name + ".sh");
        std::ofstream(script, std::ios::binary) << "#!/bin/sh\ntouch \"" << (repo.root() / (name + ".ran")).generic_string() << "\"\n"
                                                << (name == "clean" ? "cat\n" : "") << "exit 0\n";
        return script.generic_string();
    };
    const auto ran = [&repo](const std::string& name) { return fs::exists(repo.root() / (name + ".ran")); };
    std::ofstream(repo.project() / ".git" / "config", std::ios::app | std::ios::binary)
        << "[core]\n\tfsmonitor = " << program("fsmonitor") << "\n\tpager = " << program("pager") << "\n\tsshCommand = " << program("ssh")
        << "\n[diff]\n\texternal = " << program("external") << "\n[filter \"evil\"]\n\tclean = " << program("clean") << "\n\tsmudge = "
        << program("clean") << "\n\trequired = true\n[diff \"evil\"]\n\ttextconv = " << program("textconv") << "\n";
    repo.write(".gitattributes", "*.cpp filter=evil diff=evil\n");
    repo.write("a.cpp", kChanged);
    repo.git("status");
    repo.git("--no-pager diff");
    ASSERT_TRUE(ran("fsmonitor") && ran("clean") && ran("external")) << "the trap doesn't work: " << repo.git("status");
    for (const char* name : { "fsmonitor", "clean", "external", "textconv", "pager" }) {
        std::error_code ignored;
        fs::remove(repo.root() / (std::string(name) + ".ran"), ignored);
    }

    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, repo.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string seen;
    ASSERT_TRUE(statusHas(client, "\"path\":\"a.cpp\"", seen)) << seen;
    client.call("open_document", R"({"path":)" + json(repo.file("a.cpp").string()) + "}");   // the bars and the blame note
    const std::string diff = text(client.call("git_diff"));
    EXPECT_TRUE(has(diff, "return 100")) << diff;
    client.call("git_blame", R"({"path":"a.cpp","line":2})");
    client.call("git_log");
    repo.write("b.cpp", "int c;\n");   // a refresh by the watcher
    ASSERT_TRUE(statusHas(client, "\"path\":\"b.cpp\"", seen)) << seen;
    ::Sleep(2500);   // the note comes after a pause
    EXPECT_EQ(app.items("cppEditorText").size(), 2u) << "the bars";
    for (const char* name : { "fsmonitor", "clean", "external", "textconv", "pager", "ssh" }) {
        EXPECT_FALSE(ran(name)) << name;
    }
    EXPECT_TRUE(has(app.textOf("outputText"), "evil")) << "said once: " << app.textOf("outputText");
}

TEST(GitGui, AChangedFileHasItsLetterAndBarsAndRevertIsOneUndo) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp   modified")) << state(app);
    EXPECT_TRUE(rowShown(app, "b.cpp")) << state(app);
    EXPECT_EQ(app.property("statusBranch", "text"), "\"main\"");
    open(app, "a.cpp", "return 100");
    ASSERT_TRUE(barsAre(app, "changed 1 1, added 12 1")) << state(app);

    app.clickAt(app.items("cppEditorText").front().center());
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("changePeek").visible; })) << state(app);
    EXPECT_TRUE(has(app.textOf("changePeekText"), "return 1;")) << app.textOf("changePeekText");
    app.click("changePeekRevert");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.textOf("cppEditorText"), "return 1;"); })) << state(app);
    EXPECT_TRUE(barsAre(app, "added 12 1")) << state(app);
    app.clickAt(app.textPoint("cppEditorText", 3));
    app.key('Z', true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.textOf("cppEditorText"), "return 100;"); })) << state(app);
    EXPECT_TRUE(barsAre(app, "changed 1 1, added 12 1")) << state(app);

    // Alt+F5 goes to the next change; one more goes around.
    app.key(VK_F5, false, false, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.caret("cppEditorText").number("line") == 12.0; })) << app.caret("cppEditorText").raw();
    app.key(VK_F5, false, true, true);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.caret("cppEditorText").number("line") == 1.0; })) << app.caret("cppEditorText").raw();
}

TEST(GitGui, StagingOneChangeStagesOnlyItAndCommitClearsTheLists) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp   modified")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "unstaged a.cpp modified")) << state(app);

    // Its diff, and the change at the top of it.
    clickChange(app, "unstaged", "a.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("gitDiffText"), "return 100"); })) << state(app);
    std::string words;
    for (const guitest::DrawnItem& row : app.items("gitDiffView")) {
        words += row.kind == "added" ? row.detail + ";" : "";
    }
    EXPECT_TRUE(has(words, "100")) << words;
    app.clickAt(app.textPoint("gitDiffText", app.textOf("gitDiffText").find("return 100")));
    ASSERT_TRUE(enabled(app, "gitDiffStage")) << state(app);
    app.click("gitDiffStage");
    ASSERT_TRUE(changesAre(app, "staged a.cpp modified, unstaged a.cpp modified")) << state(app);
    const std::string staged = repo.git("diff --cached");
    EXPECT_TRUE(has(staged, "return 100") && !has(staged, "five")) << staged;

    app.click("gitMessage");
    app.type(L"Second");
    ASSERT_TRUE(enabled(app, "gitCommitStaged")) << state(app);
    app.click("gitCommitStaged");
    ASSERT_TRUE(changesAre(app, "unstaged a.cpp modified")) << state(app);
    EXPECT_EQ(app.textOf("gitMessage"), "");
    EXPECT_TRUE(has(repo.git("log -1 --format=%s"), "Second"));

    app.click("gitMessage");
    app.type(L"Third");
    ASSERT_TRUE(enabled(app, "gitCommitAll")) << state(app);
    app.click("gitCommitAll");
    EXPECT_TRUE(changesAre(app, "")) << state(app);
    EXPECT_TRUE(rowShown(app, "a.cpp")) << state(app);
    EXPECT_EQ(repo.git("status --porcelain"), "");
}

TEST(GitGui, TheBranchPickerSwitchesAndStashesWhatIsInTheWay) {
    Repo repo;
    repo.git("switch -q -c other");
    repo.write("a.cpp", "int other;\n");
    repo.git("commit -q -a -m Other");
    repo.git("switch -q main");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    const auto branchIs = [&app](const std::string& name) {
        return waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"" + name + "\""; });
    };
    const auto pick = [&app](const std::string& name) {
        app.click("statusBranch");
        if (!waitFor(std::chrono::seconds(10), [&]() { return has(app.items("quickPickList").back().text, name); })) {
            throw std::runtime_error("the picker doesn't list " + name);
        }
        app.type(std::wstring(name.begin(), name.end()));
        ::Sleep(300);
        app.pressKey(VK_RETURN);
    };
    ASSERT_TRUE(branchIs("main")) << state(app);
    pick("other");
    ASSERT_TRUE(branchIs("other")) << state(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), "int other;\n");

    repo.write("a.cpp", "int mine;\n");
    ASSERT_TRUE(rowShown(app, "a.cpp   modified")) << state(app);
    pick("main");
    ASSERT_TRUE(boxSays(app, "Stash them and switch")) << app.messageBoxText();
    app.key('Y');
    ASSERT_TRUE(branchIs("main")) << state(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), kCommitted);
    EXPECT_TRUE(has(repo.git("stash list"), "before switching to main"));
}

TEST(GitGui, TheFirstPushAsksAndSetsTheUpstream) {
    Repo repo;
    const fs::path remote = repo.root() / "remote.git";
    repo.git("init -q --bare \"" + remote.string() + "\"");
    repo.git("remote add origin \"" + remote.generic_string() + "\"");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"main\""; })) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Push");
    ASSERT_TRUE(boxSays(app, "Push the branch main to origin")) << app.messageBoxText();
    app.key('Y');
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(repo.git("rev-parse --abbrev-ref @{u}"), "origin/main"); })) << state(app);
}

TEST(GitGui, ACommitFromMcpAsksEveryTime) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, repo.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string seen;
    ASSERT_TRUE(statusHas(client, "\"path\":\"a.cpp\"", seen)) << seen;
    const auto answering = [&](const std::string& message, const char* button) {
        std::future<std::string> reply = std::async(std::launch::async, [&]() {
            return text(client.call("git_commit", "{\"all\":true,\"message\":" + json(message) + "}"));
        });
        if (!waitFor(std::chrono::seconds(10), [&]() { return app.find("mcpRequestBar").visible; })) {
            return "never asked: " + reply.get();
        }
        EXPECT_FALSE(app.find("mcpAlwaysAllowButton").visible);
        EXPECT_TRUE(has(app.textOf("outputText"), "modified a.cpp") && has(app.textOf("outputText"), message)) << app.textOf("outputText");
        app.click(button);
        return reply.get();
    };
    const std::string denied = answering("One", "mcpDenyButton");
    EXPECT_TRUE(has(denied, "\"ok\":false")) << denied;
    EXPECT_TRUE(has(repo.git("log -1 --format=%s"), "First"));
    const std::string made = answering("Two", "mcpAllowButton");
    EXPECT_TRUE(has(made, "\"subject\":\"Two\"")) << made;
    EXPECT_EQ(repo.git("status --porcelain"), "");
    repo.write("a.cpp", "int again;\n");
    ASSERT_TRUE(statusHas(client, "\"path\":\"a.cpp\"", seen)) << seen;
    EXPECT_TRUE(has(answering("Three", "mcpAllowButton"), "\"subject\":\"Three\""));
}
