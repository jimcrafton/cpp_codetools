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
        std::ofstream(root_ / "settings.json5", std::ios::binary) << "{ mcp: { policy: \"standard\" }, explorer: { defaultView: \"Files\" } }";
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

// `name`'s row with git's `word` at its end, after the line count and size ("a.cpp   12 lines   133 B   modified"); without
// one, a row that says nothing about git.
bool rowShown(guitest::App& app, const std::string& name, const std::string& word = {}) {
    return waitFor(std::chrono::seconds(20), [&]() {
        for (const std::string& text : app.tree("explorerTree").rowTexts()) {
            if (text.substr(0, text.find("   ")) != name) {
                continue;
            }
            const std::string last = text.substr(text.rfind("   ") == std::string::npos ? 0 : text.rfind("   ") + 3);
            if (word.empty() ? last == name || (last.size() > 2 && last.compare(last.size() - 2, 2, " B") == 0) : last == word) {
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

// "branch main, current; remote origin": the Repository view's rows, without the headings.
std::string repositoryRows(guitest::App& app) {
    std::string out;
    for (const guitest::DrawnItem& item : app.items("repositoryView")) {
        if (item.kind != "heading") {
            out += item.kind + " " + item.text + " " + item.detail + "\n";
        }
    }
    return out;
}

bool rowsHave(guitest::App& app, const std::string& part, bool there = true) {
    return waitFor(std::chrono::seconds(20), [&]() { return has(repositoryRows(app), part) == there; });
}

POINT repositoryRow(guitest::App& app, const std::string& kind, const std::string& text) {
    for (const guitest::DrawnItem& item : app.items("repositoryView")) {
        if (item.kind == kind && item.text == text) {
            return item.center();
        }
    }
    throw std::runtime_error("no " + kind + " " + text + " in the Repository view:\n" + repositoryRows(app));
}

void answerText(guitest::App& app, const std::wstring& text) {
    if (!waitFor(std::chrono::seconds(10), [&]() { return app.find("lineInput").visible; })) {
        throw std::runtime_error("nothing asked for a text");
    }
    app.key('A', true);
    app.type(text);
    app.key(VK_RETURN);
}

// HOME for the app under test: ssh's keys are looked for there, never in the user's own.
class Home {
public:
    explicit Home(const fs::path& folder) {
        fs::create_directories(folder);
        ::SetEnvironmentVariableW(L"HOME", folder.wstring().c_str());
    }
    ~Home() { ::SetEnvironmentVariableW(L"HOME", nullptr); }
};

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

// The icons of the tab showing `name`: "modified-staged source".
std::string tabIcons(guitest::App& app, const std::string& name) {
    for (const guitest::DrawnItem& item : app.items("documentTabs")) {
        if (item.kind == "tab" && item.text == name) {
            return item.parent;
        }
    }
    return "no tab";
}

TEST(GitGui, RowsAndTabsSayWhatIsStagedAndAConflictReachesItsFolder) {
    Repo repo;
    fs::create_directories(repo.project() / "sub" / "deep");
    repo.write("sub/deep/c.cpp", "int first;\n");
    repo.write("sub/plain.cpp", "int plain;\n");
    repo.git("add -A");
    repo.git("commit -q -m Sub");
    repo.git("switch -q -c other");
    repo.write("sub/deep/c.cpp", "int other;\n");
    repo.git("commit -q -a -m Other");
    repo.git("switch -q main");
    repo.write("sub/deep/c.cpp", "int mine;\n");
    repo.git("commit -q -a -m Mine");
    repo.git("merge other");
    repo.write("sub/plain.cpp", "int changed;\n");
    repo.write("a.cpp", kChanged);
    repo.git("add a.cpp");

    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "sub/", "conflict inside")) << state(app);
    EXPECT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
    open(app, "a.cpp", "return 100");
    open(app, "b.cpp", "int b");
    EXPECT_EQ(tabIcons(app, "a.cpp"), "modified-staged source");
    EXPECT_EQ(tabIcons(app, "b.cpp"), "source") << "unchanged: no gap";
    repo.write("a.cpp", kCommitted);
    EXPECT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return tabIcons(app, "a.cpp") == "modified-partly source"; })) << tabIcons(app, "a.cpp");
}

TEST(GitGui, AChangedFileHasItsStateAndBarsAndRevertIsOneUndo) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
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
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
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

TEST(GitGui, AReindentedBlockIsShownOnceAndStagedAsOneChange) {
    Repo repo;
    repo.write("b.cpp", "int f() {\n    one();\n\n    two();\n    return 1;\n}\n");
    repo.git("commit -q -a -m Plain");
    const std::string after = "int f() {\n    if (x) {\n        one();\n\n        two();\n    }\n    return 1;\n}\n";
    repo.write("b.cpp", after);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "b.cpp", "modified")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "unstaged b.cpp modified")) << state(app);
    clickChange(app, "unstaged", "b.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("gitDiffText"), "two();"); })) << state(app);
    std::string rows;
    for (const guitest::DrawnItem& row : app.items("gitDiffView")) {
        rows += row.kind == "reindented" ? row.text + "|" + row.detail + ";" : row.kind == "added" || row.kind == "removed" ? row.text + ";" : "";
    }
    EXPECT_EQ(rows, "    if (x) {;        one();|indent +4 \xC2\xB7 2 lines;        two();|;    };");
    app.clickAt(app.textPoint("gitDiffText", app.textOf("gitDiffText").find("two();")));
    ASSERT_TRUE(enabled(app, "gitDiffStage")) << state(app);
    app.click("gitDiffStage");
    ASSERT_TRUE(changesAre(app, "staged b.cpp modified")) << state(app);
    EXPECT_EQ(repo.git("show :b.cpp"), after);
}

TEST(GitGui, SideBySideStaysLevelAndOpensThatWayNextTime) {
    Repo repo;
    std::string before;
    std::string after;
    for (int i = 0; i < 60; ++i) {
        const std::string n = std::to_string(i);
        before += "int f" + n + "(int a) { return a + " + n + "; }\n";
        after += "int f" + n + "(int a) {\n    return a + " + n + ";\n}\n";
    }
    repo.write("b.cpp", before);
    repo.git("add b.cpp");
    repo.git("commit -q -m Plain");
    repo.write("b.cpp", after);
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "b.cpp", "modified")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "unstaged a.cpp modified, unstaged b.cpp modified")) << state(app);
    clickChange(app, "unstaged", "b.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("gitDiffText"), "f59"); })) << state(app);
    app.clickSegment("gitDiffLayout", 1);
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(app.textOf("gitDiffOld"), "f59") && has(app.textOf("gitDiffNew"), "f59"); })) << state(app);
    std::string rows;
    const std::vector<guitest::DrawnItem> items = app.items("gitDiffView");
    for (std::size_t i = 2; i < 8 && i < items.size(); ++i) {   // after the heading
        rows += items[i].kind + " " + items[i].text + ";";
    }
    EXPECT_EQ(rows, "removed int f0(int a) { return a + 0; };added int f0(int a) {;filler ;added     return a + 0;;filler ;added };");

    const auto apart = [&app]() {
        const double old = app.textPoint("gitDiffOld", app.textOf("gitDiffOld").find("int f10(")).y;
        const double now = app.textPoint("gitDiffNew", app.textOf("gitDiffNew").find("int f10(")).y;
        return old > now ? old - now : now - old;
    };
    const double start = app.textPoint("gitDiffOld", 0).y;
    app.wheel("gitDiffNew", -4);
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.textPoint("gitDiffOld", 0).y < start; })) << "the old text follows the new one";
    EXPECT_LE(apart(), 1.0);
    app.wheel("gitDiffOld", 2);
    EXPECT_LE(apart(), 1.0);

    clickChange(app, "unstaged", "a.cpp");
    EXPECT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("gitDiffOld"), "return 1;") && has(app.textOf("gitDiffNew"), "return 100;"); })) << state(app);
    app.click("gitDiffStage");   // the first change
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(repo.git("diff --cached"), "return 100"); })) << state(app);
}

TEST(GitGui, TheDiffStepsWithF7CopiesCodeAndTakesAChangeBack) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "unstaged a.cpp modified")) << state(app);
    clickChange(app, "unstaged", "a.cpp");
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("gitDiffText"), "return 100"); })) << state(app);
    const auto caretIn = [&app](const std::string& text) {
        return waitFor(std::chrono::seconds(5), [&]() {
            const std::string all = app.textOf("gitDiffText");
            std::size_t line = 1;
            for (const char c : all.substr(0, all.find(text))) {
                line += c == '\n' ? 1 : 0;
            }
            const double at = app.caret("gitDiffText").number("line");
            return at == static_cast<double>(line);
        });
    };
    app.clickAt(app.textPoint("gitDiffText", app.textOf("gitDiffText").find("return 100")));
    app.key(VK_F7);
    EXPECT_TRUE(caretIn("int five")) << app.caret("gitDiffText").raw() << app.textOf("gitDiffText");
    app.key(VK_F7, false, true);
    EXPECT_TRUE(caretIn("return 1;")) << app.caret("gitDiffText").raw() << app.textOf("gitDiffText");

    ASSERT_TRUE(enabled(app, "gitDiffRevert")) << state(app);
    app.click("gitDiffRevert");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !has(app.textOf("gitDiffText"), "return 100"); })) << app.textOf("gitDiffText");
    const std::string left = repo.git("diff");
    EXPECT_TRUE(has(left, "five") && !has(left, "return 100")) << "the other change stays, and it is saved: " << left;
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
        if (!waitFor(std::chrono::seconds(10), [&]() {
                const std::vector<guitest::DrawnItem> listed = app.items("quickPickList");
                return !listed.empty() && has(listed.back().text, name);
            })) {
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
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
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
    const std::string again = answering("Three", "mcpAllowButton");   // at once: the IDE hasn't seen the file change
    EXPECT_TRUE(has(again, "\"subject\":\"Three\"")) << again;
}

TEST(GitGui, TheRepositoryViewListsAndChangesTheRepository) {
    Repo repo;
    repo.git("switch -q -c other");
    repo.write("b.cpp", "int other;\n");
    repo.git("commit -q -a -m Other");
    repo.git("switch -q main");
    repo.git("remote add origin https://example.invalid/team/app.git");
    repo.write("a.cpp", kChanged);
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Repository");
    ASSERT_TRUE(rowsHave(app, "branch other")) << repositoryRows(app);
    EXPECT_TRUE(has(repositoryRows(app), "remote origin HTTPS, example.invalid")) << repositoryRows(app);

    // Stash, and what is in it.
    app.chooseMenuItem("menuBar", "Git", "Stash Changes...");
    answerText(app, L"half done");
    ASSERT_TRUE(rowsHave(app, "stash half done")) << repositoryRows(app) << state(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), kCommitted);
    app.chooseContextMenuItem(repositoryRow(app, "stash", "half done"), "Show Changes...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.items("quickPickList").empty(); }));
    app.key(VK_RETURN);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.selected && has(tab.text, "a.cpp (") && has(tab.text, " to ")) {
                return true;
            }
        }
        return false;
    })) << state(app);
    app.chooseContextMenuItem(repositoryRow(app, "stash", "half done"), "Apply and Drop");
    ASSERT_TRUE(rowsHave(app, "stash ", false)) << repositoryRows(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), kChanged);
    repo.git("commit -q -a -m Mine");

    app.chooseMenuItem("menuBar", "Git", "Create Tag...");
    answerText(app, L"v1");
    EXPECT_TRUE(rowsHave(app, "tag v1")) << repositoryRows(app);

    app.doubleClickAt(repositoryRow(app, "branch", "other"));
    EXPECT_TRUE(rowsHave(app, "branch other 1 commit, not pushed, current")) << repositoryRows(app);
    EXPECT_TRUE(has(repo.git("branch --show-current"), "other"));
}

TEST(GitGui, MergedBranchesAreDeletedTogether) {
    Repo repo;
    for (const std::string name : { "one", "two" }) {
        repo.git("switch -q -c " + name + " main");
        repo.write(name + ".cpp", "int x;\n");
        repo.git("add -A");
        repo.git("commit -q -m " + name);
        repo.git("switch -q main");
        repo.git("merge -q --no-ff -m Merge-" + name + " " + name);
    }
    repo.git("switch -q -c open");
    repo.write("a.cpp", kChanged);
    repo.git("commit -q -a -m Open");
    repo.git("switch -q main");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"main\""; })) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Repository");
    ASSERT_TRUE(rowsHave(app, "command Delete the 2 merged branches")) << repositoryRows(app);
    for (const guitest::DrawnItem& item : app.items("repositoryView")) {
        if (item.kind == "command") {
            app.clickAt(item.center(), true, false);   // a message box: it doesn't get idle
            break;
        }
    }
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.messageBoxText(), "Delete these 2 branches?"); })) << app.messageBoxText();
    app.pressKey('Y');
    EXPECT_TRUE(rowsHave(app, "branch one", false)) << repositoryRows(app);
    const std::string left = repo.git("branch --format=%(refname:short)");
    EXPECT_TRUE(!has(left, "one") && !has(left, "two") && has(left, "open") && has(left, "main")) << left;
}

TEST(GitGui, TheHistoryTabShowsBranchesAndTheirCommits) {
    Repo repo;
    repo.git("switch -q -c work");
    repo.write("w.cpp", "int w;\n");
    repo.git("add -A");
    repo.git("commit -q -m Work-one");
    repo.git("switch -q main");
    for (int i = 0; i < 6; ++i) {
        repo.write("a.cpp", "int a" + std::to_string(i) + ";\n");
        repo.git("commit -q -a -m Main-" + std::to_string(i));
    }
    repo.git("merge -q --no-ff -m Merge-work work");
    const auto rows = [](guitest::App& app) {
        std::string all;
        for (const guitest::DrawnItem& item : app.items("gitHistoryView")) {
            all += item.kind + " " + item.text + " [" + item.detail + "]" + (item.selected ? " selected" : "") + "\n";
        }
        return all;
    };
    const auto shows = [&rows](guitest::App& app, const std::string& part) {
        return waitFor(std::chrono::seconds(20), [&]() { return has(rows(app), part); });
    };
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"main\""; })) << state(app);
    app.chooseMenuItem("menuBar", "Git", "History");
    ASSERT_TRUE(shows(app, "merge Merge-work [main] selected")) << rows(app);
    EXPECT_TRUE(has(rows(app), "fold ")) << rows(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.property("historyFileCount", "text"), "1 file"); }));

    // A fold opens at a click, and all of them with the switch.
    for (const guitest::DrawnItem& item : app.items("gitHistoryView")) {
        if (item.kind == "fold") {
            app.clickAt(item.center());
            break;
        }
    }
    EXPECT_TRUE(shows(app, "commit Main-5 [] selected") || shows(app, "commit Main-4 [] selected")) << rows(app);
    app.clickSegment("historyFolds", 1);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !has(rows(app), "fold "); })) << rows(app);
    EXPECT_TRUE(shows(app, "commit First")) << rows(app);

    // Finding: the first that has it is selected.
    app.click("historyFind");
    app.type(L"work-one");
    EXPECT_TRUE(shows(app, "commit Work-one [work] selected")) << rows(app);
    EXPECT_TRUE(has(app.property("historyAbout", "text"), "1 commit has")) << app.property("historyAbout", "text");
    app.key(VK_ESCAPE);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !has(rows(app), "faded"); })) << rows(app);

    // What the commit changed.
    app.click("historyShowChanges");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        for (const guitest::DrawnItem& tab : app.items("documentTabs")) {
            if (tab.selected && has(tab.text, "w.cpp (")) {
                return true;
            }
        }
        return false;
    })) << state(app);

    // From the Repository view, for one branch; and it follows what is committed elsewhere.
    app.chooseMenuItem("menuBar", "Git", "Repository");
    ASSERT_TRUE(rowsHave(app, "branch work")) << repositoryRows(app);
    app.chooseContextMenuItem(repositoryRow(app, "branch", "work"), "Show in History");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.property("historyAbout", "text"), "work: 1 commit, in main since"); }))
        << app.property("historyAbout", "text");
    repo.write("a.cpp", "int later;\n");
    repo.git("commit -q -a -m Later");
    EXPECT_TRUE(shows(app, "commit Later [main")) << rows(app);
}

TEST(GitGui, AFilesHistoryFollowsItsRenameAndLeadsToTheGraph) {
    Repo repo;
    repo.git("mv a.cpp moved.cpp");
    repo.git("commit -q -m Moved");
    repo.write("moved.cpp", kChanged);
    repo.git("commit -q -a -m Changed");
    repo.write("b.cpp", "int other;\n");
    repo.git("add -A");
    repo.git("commit -q -m Not-it");
    const auto rows = [](guitest::App& app) {
        std::string all;
        for (const guitest::DrawnItem& item : app.items("gitHistoryView")) {
            all += item.text + (item.selected ? " selected" : "") + "\n";
        }
        return all;
    };
    const auto shows = [&rows](guitest::App& app, const std::string& part) {
        return waitFor(std::chrono::seconds(20), [&]() { return has(rows(app), part); });
    };
    const auto tab = [](guitest::App& app, const std::string& part) {
        return waitFor(std::chrono::seconds(10), [&]() {
            for (const guitest::DrawnItem& one : app.items("documentTabs")) {
                if (one.selected && has(one.text, part)) {
                    return true;
                }
            }
            return false;
        });
    };
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"main\""; })) << state(app);
    ASSERT_TRUE(rowShown(app, "moved.cpp")) << state(app);
    open(app, "moved.cpp", "return 100");
    app.chooseMenuItem("menuBar", "Git", "History of This File");
    ASSERT_TRUE(tab(app, "History of moved.cpp")) << state(app);
    ASSERT_TRUE(shows(app, "Changed selected")) << rows(app);
    EXPECT_TRUE(has(rows(app), "Moved  (was a.cpp)") && has(rows(app), "First") && !has(rows(app), "Not-it")) << rows(app);
    EXPECT_FALSE(app.find("historyFolds").visible);

    // Two versions, over the rename.
    for (const guitest::DrawnItem& item : app.items("gitHistoryView")) {
        if (has(item.text, "First")) {
            app.clickAt(item.center());
        }
    }
    ASSERT_TRUE(shows(app, "First selected")) << rows(app);
    app.click("historyCompare");
    EXPECT_TRUE(tab(app, "moved.cpp (")) << state(app);
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.property("gitDiffTitle", "text"), "2 changes"); })) << app.property("gitDiffTitle", "text");

    app.chooseMenuItem("menuBar", "Git", "History");
    ASSERT_TRUE(shows(app, "Not-it selected")) << rows(app);
}

// Two conflicts in a.cpp, with enough lines between that git keeps them apart, and one in b.cpp.
void makeConflicts(const Repo& repo) {
    const auto text = [](const std::string& sync, const std::string& last) { return "int before;\n" + sync + "int one;\nint two;\nint three;\nint four;\nint five;\nint six;\n" + last; };
    repo.write("a.cpp", text("int sync();\n", "int last = 1;\n"));
    repo.git("commit -q -a -m Second");
    repo.git("switch -q -c feature");
    repo.write("a.cpp", text("bool sync();\nbool syncAll();\n", "int last = 2;\n"));
    repo.write("b.cpp", "int theirs;\n");
    repo.git("commit -q -a -m Answers");
    repo.git("switch -q main");
    repo.write("a.cpp", text("void sync();\n", "int last = 3;\n"));
    repo.write("b.cpp", "int mine;\n");
    repo.git("commit -q -a -m Retries");
}

bool barSays(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(15), [&]() { return app.find("conflictBar").visible && has(app.property("conflictText", "text"), part); });
}

void clickLink(guitest::App& app, const std::string& link) {
    for (const guitest::DrawnItem& item : app.items("cppEditorText")) {
        if (item.kind == "link" && item.text == link) {
            app.clickAt(item.center());
            return;
        }
    }
    throw std::runtime_error("no link " + link);
}

// A sign or a link in one of the merge editor's panes.
void clickIn(guitest::App& app, const std::string& pane, const std::string& kind, const std::string& text, const std::string& detail = "") {
    for (const guitest::DrawnItem& item : app.items(pane)) {
        if (item.kind == kind && item.text == text && (detail.empty() || item.detail == detail)) {
            app.clickAt(item.center());
            return;
        }
    }
    throw std::runtime_error("no " + kind + " " + text + " in " + pane);
}

bool mergeSays(guitest::App& app, const std::string& part) {
    return waitFor(std::chrono::seconds(15), [&]() { return app.find("mergeText").visible && has(app.property("mergeText", "text"), part); });
}

// What a conflict's head says, and its lines.
std::string mergeState(guitest::App& app) {
    std::string all;
    for (const guitest::DrawnItem& item : app.items("mergeView")) {
        all += item.kind + " " + item.text + "\n" + item.detail;
    }
    return all;
}

TEST(GitGui, AMergeIsPutTogetherSavedHalfwayAndStaged) {
    Repo repo;
    makeConflicts(repo);
    repo.git("merge feature");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "conflicted")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "conflict a.cpp conflicted, 2 conflicts, conflict b.cpp conflicted, 1 conflict")) << changes(app);
    clickChange(app, "conflict", "a.cpp");
    ASSERT_TRUE(barSays(app, "Conflict 1 of 2")) << state(app);
    app.click("conflictMerge");
    ASSERT_TRUE(mergeSays(app, "Conflict 1 of 2.")) << state(app);
    EXPECT_TRUE(has(app.property("mergeMineTitle", "text"), "Mine: main")) << app.property("mergeMineTitle", "text");
    EXPECT_TRUE(has(app.property("mergeTheirsTitle", "text"), "Theirs: feature")) << app.property("mergeTheirsTitle", "text");
    EXPECT_FALSE(app.find("mergeStage").enabled);

    // A side, then a line of the other; typing in it; undone together with what it was in.
    clickIn(app, "mergeTheirs", "link", "Take Theirs");
    ASSERT_TRUE(mergeSays(app, "1 left")) << mergeState(app);
    clickIn(app, "mergeTheirs", "sign", "\xE2\x9C\x93");   // the first line out again
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(mergeState(app), "Conflict 1: 1 of theirs\nbool syncAll();\nopen"); })) << mergeState(app);
    app.type(L"// ");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(mergeState(app), "edited by hand\n// bool syncAll();\n"); })) << mergeState(app);

    // Halfway: what isn't settled is in the file as git wrote it.
    app.key('S', true);
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(readFile(repo.file("a.cpp")), "int before;\n// bool syncAll();\nint one;"); })) << readFile(repo.file("a.cpp"));
    EXPECT_TRUE(has(readFile(repo.file("a.cpp")), "<<<<<<< HEAD\nint last = 3;\n=======\nint last = 2;\n>>>>>>> feature\n")) << readFile(repo.file("a.cpp"));

    app.key(VK_F7);
    ASSERT_TRUE(mergeSays(app, "Conflict 2 of 2, 1 left")) << mergeState(app);
    clickIn(app, "mergeResult", "link", "Leave Empty");
    ASSERT_TRUE(mergeSays(app, "Every conflict here is settled")) << mergeState(app);
    app.key('Z', true);
    ASSERT_TRUE(mergeSays(app, "1 left")) << mergeState(app);
    app.key('Y', true);
    ASSERT_TRUE(mergeSays(app, "Every conflict here is settled")) << mergeState(app);
    app.click("mergeStage");
    ASSERT_TRUE(mergeSays(app, "Staged. 1 file to settle.")) << state(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), "int before;\n// bool syncAll();\nint one;\nint two;\nint three;\nint four;\nint five;\nint six;\n");
    EXPECT_TRUE(has(repo.git("status --porcelain"), "M  a.cpp")) << repo.git("status --porcelain");

    app.click("mergeStage");   // the next file
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.property("mergeResultTitle", "text"), "b.cpp"); })) << state(app);
    app.click("mergeShowBefore");
    ASSERT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return app.find("mergeBefore").visible; }));
}

// The answer is the fake sidecar's: no engine, no account.
TEST(GitGui, ClaudeCombinesAConflictAndOneUndoTakesItOut) {
    Repo repo;
    makeConflicts(repo);
    repo.git("merge feature");
    std::vector<std::string> arguments = repo.arguments(pipeName());   // Claude refuses to start without MCP
    for (const std::string& more : { std::string("--claude-sidecar"), std::string(FAKE_SIDECAR_EXE), std::string("--claude-scenario"), std::string("combines") }) {
        arguments.push_back(more);
    }
    guitest::App app(CODETOOLS_EXE, arguments);
    ASSERT_TRUE(rowShown(app, "a.cpp", "conflicted")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "conflict a.cpp conflicted, 2 conflicts, conflict b.cpp conflicted, 1 conflict")) << changes(app);
    clickChange(app, "conflict", "a.cpp");
    ASSERT_TRUE(barSays(app, "Conflict 1 of 2")) << state(app);
    app.click("conflictMerge");
    ASSERT_TRUE(mergeSays(app, "Conflict 1 of 2.")) << state(app);
    clickIn(app, "mergeResult", "link", "Ask Claude");
    ASSERT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return has(mergeState(app), "edited by hand\nbool sync(int retries);\n"); })) << mergeState(app);
    EXPECT_TRUE(has(readFile(repo.file("a.cpp")), "<<<<<<< HEAD\nvoid sync();")) << "nothing is saved by itself";
    app.click("mergeUndo");
    EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&]() { return has(mergeState(app), "Conflict 1: nothing taken yet"); })) << mergeState(app);
}

TEST(GitGui, ConflictsAreSettledComparedStagedAndCommitted) {
    Repo repo;
    makeConflicts(repo);
    repo.git("merge feature");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "conflicted")) << state(app);
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "conflict a.cpp conflicted, 2 conflicts, conflict b.cpp conflicted, 1 conflict")) << changes(app);
    EXPECT_TRUE(has(app.property("gitMergeText", "text"), "Merging feature into main: 2 files to settle")) << app.property("gitMergeText", "text");
    EXPECT_TRUE(has(app.textOf("gitMessage"), "Merge branch 'feature'")) << app.textOf("gitMessage");
    EXPECT_FALSE(app.find("gitCommitStaged").enabled);
    EXPECT_FALSE(app.find("gitCommitAll").enabled) << "it would commit the markers";

    clickChange(app, "conflict", "a.cpp");
    ASSERT_TRUE(barSays(app, "Conflict 1 of 2")) << state(app);
    app.key(VK_F7);
    EXPECT_TRUE(barSays(app, "Conflict 2 of 2"));
    app.key(VK_F7);
    EXPECT_TRUE(barSays(app, "Conflict 1 of 2")) << "around the end";

    // Compared in a tab of its own; choosing there settles it here.
    clickLink(app, "Compare");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return app.find("gitDiffChoice3").visible; })) << state(app);
    EXPECT_TRUE(has(app.property("gitDiffOldTitle", "text"), "Mine: main")) << app.property("gitDiffOldTitle", "text");
    app.click("gitDiffChoice3");
    ASSERT_TRUE(barSays(app, "1 settled")) << state(app);
    EXPECT_TRUE(barSays(app, "Similar lines from both sides"));
    EXPECT_TRUE(has(app.textOf("cppEditorText"), "void sync();")) << app.textOf("cppEditorText");
    EXPECT_TRUE(has(app.textOf("cppEditorText"), "bool sync();")) << app.textOf("cppEditorText");

    app.click("conflictUndo");
    ASSERT_TRUE(barSays(app, "Conflict 1 of 2")) << "one undo brings all of it back";
    clickLink(app, "Keep Theirs");
    ASSERT_TRUE(barSays(app, "Conflict 1 of 1")) << state(app);
    clickLink(app, "Keep Mine");
    ASSERT_TRUE(barSays(app, "No conflicts left")) << state(app);
    app.click("conflictPrimary");
    ASSERT_TRUE(barSays(app, "1 file to settle")) << state(app);
    EXPECT_EQ(readFile(repo.file("a.cpp")), "int before;\nbool sync();\nbool syncAll();\nint one;\nint two;\nint three;\nint four;\nint five;\nint six;\nint last = 3;\n");

    app.click("conflictPrimary");   // the next file
    ASSERT_TRUE(waitFor(std::chrono::seconds(15), [&]() { return has(app.textOf("cppEditorText"), "int theirs;"); })) << state(app);
    ASSERT_TRUE(barSays(app, "Conflict 1 of 1")) << state(app);
    clickLink(app, "Keep Mine");
    ASSERT_TRUE(barSays(app, "No conflicts left")) << state(app);
    app.click("conflictPrimary");
    ASSERT_TRUE(barSays(app, "Every conflict is settled")) << state(app);
    ASSERT_TRUE(enabled(app, "gitCommitStaged")) << state(app);
    app.click("gitCommitStaged");
    ASSERT_TRUE(changesAre(app, "")) << changes(app);
    EXPECT_TRUE(has(repo.git("log -1 --format=%s:%P"), "Merge branch 'feature':")) << repo.git("log -1");
    EXPECT_FALSE(has(repo.git("grep -n -e '<<<<<<<' HEAD"), "a.cpp"));
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return !app.find("conflictBar").visible; }));
}

TEST(GitGui, StagingAFileWithMarkersAsksAndAMergeCanBeGivenUp) {
    Repo repo;
    makeConflicts(repo);
    repo.git("merge feature");
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    app.chooseMenuItem("menuBar", "Git", "Commit...");
    ASSERT_TRUE(changesAre(app, "conflict a.cpp conflicted, 2 conflicts, conflict b.cpp conflicted, 1 conflict")) << changes(app);
    app.clickAt(app.find("gitStageAll").center(), true, false);
    ASSERT_TRUE(boxSays(app, "2 files still have conflict markers")) << app.messageBoxText();
    app.pressKey('N');
    ::Sleep(500);
    EXPECT_TRUE(has(repo.git("status --porcelain"), "UU a.cpp"));
    app.clickAt(app.find("gitGiveUpMerge").center(), true, false);
    ASSERT_TRUE(boxSays(app, "Give up the merge?")) << app.messageBoxText();
    app.pressKey('Y');
    ASSERT_TRUE(changesAre(app, "")) << changes(app);
    EXPECT_FALSE(fs::exists(repo.project() / ".git" / "MERGE_HEAD"));
    EXPECT_FALSE(app.find("gitMergeRow").visible);
    EXPECT_EQ(app.textOf("gitMessage"), "") << "git's message goes with the merge";
}

TEST(GitGui, AnSshKeyIsMadeWithItsPassphrase) {
    Repo repo;
    repo.git("remote add origin https://example.invalid/team/app.git");
    const Home home(repo.root() / "home");
    const fs::path key = repo.root() / "home" / ".ssh" / "id_ed25519";
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("statusBranch", "text") == "\"main\""; })) << state(app);
    app.chooseMenuItem("menuBar", "Git", "SSH Keys...");
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() { return has(app.property("sshKeyTitle", "text"), "may not need"); }));
    app.click("sshKeyNext");
    app.click("sshKeyCreate");
    EXPECT_EQ(fs::path(app.textOf("sshKeyFile")), key);
    app.click("sshKeyPass");
    app.type(L"one two three");
    app.click("sshKeyNext");
    EXPECT_TRUE(has(app.property("sshKeyNote", "text"), "differ"));
    app.click("sshKeyAgain");
    app.type(L"one two three");
    app.click("sshKeyNext");
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return has(app.property("sshKeyTitle", "text"), "Add the public key"); }))
        << app.property("sshKeyNote", "text");
    std::string line = readFile(fs::path(key) += ".pub");
    line.erase(line.find_last_not_of("\r\n") + 1);
    EXPECT_EQ(app.textOf("sshKeyPublic"), line);
    EXPECT_FALSE(has(readFile(key), "one two three"));

    // Nothing answers there.
    app.click("sshKeyNext");
    EXPECT_TRUE(waitFor(std::chrono::seconds(30), [&]() { return has(app.property("sshKeyNote", "text"), "example.invalid"); }))
        << app.property("sshKeyNote", "text");
    app.click("sshKeyClose");
    EXPECT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        try {
            return !app.find("sshKeyNext").visible;
        } catch (const std::exception&) {
            return true;
        }
    }));
    EXPECT_TRUE(has(repo.git("remote get-url origin"), "https://")) << "unchanged";
}

TEST(GitGui, TheChangesPanelDocksOnAnySide) {
    Repo repo;
    repo.write("a.cpp", kChanged);
    {
        guitest::App app(CODETOOLS_EXE, repo.arguments());
        ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
        app.chooseMenuItem("menuBar", "View", "Changes");
        ASSERT_TRUE(changesAre(app, "unstaged a.cpp modified")) << state(app);
        const guitest::ScreenRect left = app.find("leftArea");
        const guitest::ScreenRect documents = app.find("documentArea");

        // From the left to the bottom's tabs, whatever is there now.
        app.chooseMenuItem("menuBar", "View", "Output");
        const guitest::ScreenRect bottom = app.find("bottomArea");
        app.drag(app.find("changesDockTab").center(), POINT{ static_cast<LONG>(bottom.x + bottom.w / 2), static_cast<LONG>(bottom.y + bottom.h / 2) });
        EXPECT_GT(app.find("changesPanelView").y, bottom.y) << "in the bottom area";

        // To the right edge, which its area opens at.
        app.chooseMenuItem("menuBar", "View", "Claude");
        const guitest::ScreenRect right = app.find("rightArea");
        app.drag(app.find("changesDockTab").center(), POINT{ static_cast<LONG>(right.x + right.w / 2), static_cast<LONG>(right.y + right.h / 2) });
        EXPECT_GE(app.find("changesPanelView").x, documents.x);
        EXPECT_GE(app.find("changesPanelView").x, right.x - 1);
        EXPECT_NEAR(app.find("leftArea").w, left.w, 1.0) << "the explorer is still there";
        ::Sleep(1500);   // the layout is saved a moment later
        app.requestClose();
        ::Sleep(1500);
    }
    guitest::App app(CODETOOLS_EXE, repo.arguments());
    ASSERT_TRUE(rowShown(app, "a.cpp", "modified")) << state(app);
    app.chooseMenuItem("menuBar", "View", "Changes");
    EXPECT_GE(app.find("changesPanelView").x, app.find("rightArea").x - 1) << "as it was left";
}

// The result is shorter than the sides there: they were scrolled past their own "Take" heads.
TEST(GitMcp, AConflictOnTheFirstLineShowsTheHeadsOfBothSides) {
    Repo repo;
    repo.write("notes.txt", "one\n");
    repo.git("add -A");
    repo.git("commit -q -m Notes");
    repo.git("switch -q -c other");
    repo.write("notes.txt", "theirs\n");
    repo.git("commit -q -a -m Other");
    repo.git("switch -q main");
    repo.write("notes.txt", "mine\n");
    repo.git("commit -q -a -m Mine");
    repo.git("merge other");
    const std::string pipe = pipeName();
    guitest::App app(CODETOOLS_EXE, repo.arguments(pipe));
    guitest::McpClient client(pipe);
    std::string seen;
    ASSERT_TRUE(statusHas(client, "conflicted", seen)) << seen;
    client.call("open_document", "{\"path\":\"" + repo.file("notes.txt").generic_string() + "\"}");
    std::string ran;   // enabled once the open file's conflict is known
    ASSERT_TRUE(waitFor(std::chrono::seconds(10), [&]() {
        ran = text(client.call("run_command", R"({"id":"git.mergeEditor"})"));
        return has(ran, "\"ok\":true");
    })) << ran;
    ASSERT_TRUE(waitFor(std::chrono::seconds(20), [&]() { return app.property("mergeText", "text").find("Conflict 1 of 1") != std::string::npos; })) << ran;
    for (const auto& [pane, link] : { std::pair("mergeMine", "Take Mine"), std::pair("mergeTheirs", "Take Theirs") }) {
        std::string drawn;
        EXPECT_TRUE(waitFor(std::chrono::seconds(5), [&, pane = pane, link = link]() {
            drawn.clear();
            for (const guitest::DrawnItem& item : app.items(pane)) {
                drawn += item.kind + " " + item.text + "\n";
            }
            return has(drawn, link);
        })) << pane << ":\n" << drawn;
    }
}
