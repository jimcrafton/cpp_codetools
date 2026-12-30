// remote/push.h and remote/process.h: which files are the project's, and making the host's copy the same, against the real agent in WSL. And remote/elf.h.
#include "remotehost.h"

#include <remote/elf.h>
#include <remote/process.h>
#include <remote/push.h>

#include <build/process.h>
#include <build/session.h>
#include <git/client.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace remote;
using namespace remotehost;
namespace fs = std::filesystem;

namespace {

const std::atomic<bool> kNever{false};

class Folder {
public:
    explicit Folder(const char* name)
        : path_(fs::canonical(fs::temp_directory_path()) / (std::string("codetools_push_") + name + "_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(path_);
    }
    ~Folder() {
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(path_, ec)) {   // git's objects are read-only
            fs::permissions(entry.path(), fs::perms::owner_write, fs::perm_options::add, ec);
        }
        fs::remove_all(path_, ec);
    }
    const fs::path& path() const { return path_; }
    void write(const std::string& name, const std::string& text) const {
        const fs::path file = path_ / fs::u8path(name);
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    void git(const std::vector<std::string>& args) const {
        build::ProcessOptions options;
        options.args = {"git", "-c", "user.name=t", "-c", "user.email=t@t", "-c", "core.autocrlf=false"};
        options.args.insert(options.args.end(), args.begin(), args.end());
        options.cwd = path_;
        std::vector<std::string> lines;
        std::string error;
        EXPECT_EQ(build::runAndCapture(options, lines, error), 0) << error << (lines.empty() ? "" : lines.back());
    }

private:
    fs::path path_;
};

std::vector<std::string> paths(const FileList& list) {
    std::vector<std::string> out;
    for (const LocalFile& file : list.files) {
        out.push_back(file.path + (file.executable ? "*" : ""));
    }
    std::sort(out.begin(), out.end());
    return out;
}

using Names = std::vector<std::string>;

} // namespace

TEST(RemoteWork, NamesAndPathsThatLeaveTheFolderAreRefused) {
    for (const char* good : {"a", "a/b.c", "a b/\xC5\xBC", "..a/b..", "a/.hidden"}) {
        EXPECT_TRUE(safeRelative(good)) << good;
    }
    for (const char* bad : {"", "/a", "a/", "a//b", ".", "..", "../a", "a/../b", "a/./b", "a/.."}) {
        EXPECT_FALSE(safeRelative(bad)) << bad;
    }
    EXPECT_FALSE(safeRelative(std::string("a\0b", 3)));
    EXPECT_TRUE(safeName("my-app_1.0"));
    for (const char* bad : {"", ".", "..", ".a", "-a", "a/b", "a b"}) {
        EXPECT_FALSE(safeName(bad)) << bad;
    }
    for (const char* text : {"", "..", "a/b", "-x", "\xC5\xBC\xC3\xB3", "My App"}) {
        EXPECT_TRUE(safeName(nameFrom(text))) << text;
    }
}

TEST(RemoteWork, TheListOfFilesReadsBack) {
    const Wanted file{true, std::string(64, 'a'), 1234, "a b/c.txt"};
    std::string list = file.text() + Wanted{false, std::string(64, '0'), 0, "x"}.text();
    std::size_t at = 0;
    Wanted read;
    ASSERT_TRUE(Wanted::read(list, at, read));
    EXPECT_TRUE(read.executable);
    EXPECT_EQ(read.size, 1234u);
    EXPECT_EQ(read.path, "a b/c.txt");
    ASSERT_TRUE(Wanted::read(list, at, read));
    EXPECT_EQ(read.path, "x");
    EXPECT_EQ(at, list.size());
    for (const std::string& bad : {std::string("x"), std::string("\0", 1), Wanted{false, std::string(64, 'a'), 1, "../x"}.text(), Wanted{false, std::string(64, 'Z'), 1, "x"}.text(),
                                   Wanted{false, "abc", 1, "x"}.text()}) {
        at = 0;
        EXPECT_FALSE(Wanted::read(bad, at, read));
    }
}

TEST(RemoteFiles, GitSaysWhichFilesAreTheProjects) {
    const Folder f("git");
    f.git({"init", "-q"});
    f.write(".gitignore", "*.log\nsecret/\n");
    f.write("sub/run.sh", "#!/bin/sh\n");
    f.write("sub/a b.cpp", "a");
    f.write("gone.txt", "x");
    f.git({"add", "."});
    f.git({"update-index", "--chmod=+x", "sub/run.sh"});
    f.git({"commit", "-qm", "x"});
    fs::remove(f.path() / "gone.txt");
    f.write("new.txt", "x");
    f.write("a.log", "x");
    f.write("secret/key", "x");
    f.write(".codetools/workspace.json5", "{}");
    const git::Found found = git::findRepository(f.path());
    ASSERT_TRUE(found.found) << found.problem;
    const Folder empty("empty");
    git::Client client(git::findGit(build::currentEnvironment(), f.path()), found.repository, empty.path());
    std::string error;
    EXPECT_EQ(paths(filesOf(f.path(), &client, kNever, error)), (Names{".gitignore", "new.txt", "sub/a b.cpp", "sub/run.sh*"})) << error;
    EXPECT_EQ(paths(filesOf(f.path() / "sub", &client, kNever, error)), (Names{"a b.cpp", "run.sh*"})) << error;
}

TEST(RemoteFiles, WithoutGitBuildOutputAndKeysStayHere) {
    const Folder f("plain");
    for (const char* name : {"main.cpp", "src/a.h", "build/x.txt", "out/y.txt", ".env", "keys/server.pem", ".ssh/id_rsa", "id_ed25519", "a.obj", "data/run.txt", ".codetools/x"}) {
        f.write(name, "x");
    }
    std::string error;
    EXPECT_EQ(paths(filesOf(f.path(), nullptr, kNever, error)), (Names{"data/run.txt", "main.cpp", "src/a.h"})) << error;
}

TEST(RemoteFiles, WhatTheUserNamesIsSentWhateverItIsButOnlyFromTheProject) {
    const Folder f("named");
    for (const char* name : {"data/a.txt", "data/build/b.obj", "data/.env", "one.txt", "two.txt", ".git/config"}) {
        f.write(name, "x");
    }
    std::string error;
    EXPECT_EQ(paths(filesNamed(f.path(), {"data/", ".\\one.txt", "ONE.TXT", "data/a.txt"}, kNever, error)), (Names{"data/.env", "data/a.txt", "data/build/b.obj", "one.txt"})) << error;
    EXPECT_EQ(error, "");
    for (const char* bad : {"", ".", "..", "../x", "data/../../x", "C:/Windows/win.ini", "//server/share/x", "/x", "none.txt", ".git", ".git/config"}) {
        error.clear();
        EXPECT_TRUE(filesNamed(f.path(), {bad}, kNever, error).files.empty()) << bad;
        EXPECT_NE(error, "") << bad;
    }
}

TEST(RemotePaths, EachSideFindsTheOthersFile) {
    const PathMap map("D:/Code/My App/", "/home/me/work/app/");
    EXPECT_EQ(map.toRemote("D:/Code/My App/src/a.cpp"), "/home/me/work/app/src/a.cpp");
    EXPECT_EQ(map.toRemote("d:\\code\\my app\\x\\..\\src\\a.cpp"), "/home/me/work/app/src/a.cpp");
    EXPECT_EQ(map.toRemote("D:/Code/My App"), "/home/me/work/app");
    EXPECT_EQ(map.toRemote("D:/Code/My App 2/a.cpp"), "");
    EXPECT_EQ(map.toRemote("D:/Code/My App/../x"), "");
    EXPECT_EQ(map.toLocal("/home/me/work/app/src/a.cpp"), fs::path("D:\\Code\\My App\\src\\a.cpp"));
    EXPECT_EQ(map.toLocal("/home/me/work/app/build/../src//a.cpp"), fs::path("D:\\Code\\My App\\src\\a.cpp"));
    for (const char* other : {"", "src/a.cpp", "/usr/include/stdio.h", "/home/me/work/app2/a", "/home/me/work/app/../x", "/home/me/work/app/a:b", "/home/me/work/app/..\\..\\x"}) {
        EXPECT_EQ(map.toLocal(other), fs::path()) << other;
    }
}

class RemotePush : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        host_ = std::make_unique<Connected>(wslHost(), home_.folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
        there_ = home_.folder() + "/.codetools/work/proj/src";
    }
    PushResult push(const std::string& area = kSourceArea) {
        std::string error;
        FileList list = filesOf(local_.path(), nullptr, kNever, error);
        for (LocalFile& file : list.files) {
            file.executable = file.path.find(".sh") != std::string::npos;
        }
        PushResult result = remote::push(host_->agent, "proj", area, list.files, sums_, kNever, {});
        std::sort(result.sent.begin(), result.sent.end());
        std::sort(result.conflicts.begin(), result.conflicts.end());
        return result;
    }
    std::string there(const std::string& script) { return wsl("cd " + there_ + " && " + script); }

    const Home home_;
    const Folder local_{"local"};
    SumCache sums_;
    std::unique_ptr<Connected> host_;
    std::string there_;
};

// The step's "Done when": only what differs is sent; delete and rename work.
TEST_F(RemotePush, OnlyWhatDiffersIsSentAndDeletesAndRenamesFollow) {
    local_.write("main.cpp", "one");
    local_.write("src/deep/a.h", "a");
    local_.write("run.sh", "#!/bin/sh\necho hi\n");
    local_.write("empty.txt", "");
    local_.write("na me \xC5\xBC.txt", "odd");
    PushResult result = push();
    ASSERT_EQ(result.error, "");
    EXPECT_EQ(result.sent.size(), 5u);
    EXPECT_EQ(there("cat main.cpp src/deep/a.h && ./run.sh && find . -type f | wc -l"), "oneahi\n5");
    EXPECT_EQ(there("test -x main.cpp || echo plain"), "plain");

    result = push();
    ASSERT_EQ(result.error, "");
    EXPECT_TRUE(result.sent.empty()) << result.sent.front();

    local_.write("main.cpp", "two!");
    result = push();
    ASSERT_EQ(result.error, "");
    EXPECT_EQ(result.sent, (Names{"main.cpp"}));
    EXPECT_EQ(there("cat main.cpp"), "two!");

    fs::create_directories(local_.path() / "moved");
    fs::rename(local_.path() / "src" / "deep" / "a.h", local_.path() / "moved" / "b.h");
    fs::remove(local_.path() / "empty.txt");
    result = push();
    ASSERT_EQ(result.error, "");
    EXPECT_EQ(result.sent, (Names{"moved/b.h"}));
    EXPECT_EQ(result.removed, (Names{"empty.txt", "src/deep/a.h"}));
    EXPECT_EQ(there("ls | tr '\\n' ' '"), "main.cpp moved na me \xC5\xBC.txt run.sh ") << "src is gone too, as nothing is left in it";

    // A file that becomes a folder, and back.
    fs::remove(local_.path() / "main.cpp");
    local_.write("main.cpp/x", "in");
    ASSERT_EQ(push().error, "");
    EXPECT_EQ(there("cat main.cpp/x"), "in");
    fs::remove_all(local_.path() / "main.cpp");
    local_.write("main.cpp", "back");
    ASSERT_EQ(push().error, "");
    EXPECT_EQ(there("cat main.cpp"), "back");
}

// "a file changed on the host stops the push"
TEST_F(RemotePush, WhatChangedOnTheHostStopsItBeforeAnything) {
    local_.write("a.txt", "a");
    local_.write("b.txt", "b");
    local_.write("c.txt", "c");
    ASSERT_EQ(push().error, "");
    there("echo mine > a.txt && echo mine > b.txt && echo mine > other.txt");
    local_.write("a.txt", "a2");
    fs::remove(local_.path() / "b.txt");
    local_.write("c.txt", "c2");
    local_.write("other.txt", "ours");
    PushResult result = push();
    EXPECT_NE(result.error, "");
    EXPECT_EQ(result.conflicts, (Names{"a.txt", "b.txt", "other.txt"}));
    EXPECT_EQ(there("cat a.txt b.txt other.txt c.txt"), "mine\nmine\nmine\nc") << "c.txt had no trouble, and still nothing was sent";

    // The user settles it there; then it goes on. A build's files, which we never sent, are no conflict and stay.
    there("rm a.txt b.txt other.txt && mkdir -p build && echo made > build/x.o");
    result = push();
    EXPECT_EQ(result.error, "");
    EXPECT_EQ(there("cat a.txt other.txt c.txt build/x.o"), "a2oursc2made");

    // Changed in the same way on both sides.
    there("printf same > a.txt");
    local_.write("a.txt", "same");
    result = push();
    EXPECT_EQ(result.error, "");
    EXPECT_TRUE(result.sent.empty());
}

TEST_F(RemotePush, NothingIsWrittenThroughALinkOnTheHost) {
    local_.write("dir/a.txt", "a");
    local_.write("b.txt", "b");
    ASSERT_EQ(push().error, "");
    const std::string outside = home_.folder() + "/outside";
    wsl("mkdir " + outside + " && echo keep > " + outside + "/a.txt && cd " + there_ + " && rm -r dir b.txt && ln -s " + outside + " dir && ln -s " + outside + "/a.txt b.txt");
    local_.write("dir/a.txt", "new");
    EXPECT_EQ(push().conflicts, (Names{"b.txt", "dir/a.txt"}));
    fs::remove(local_.path() / "dir" / "a.txt");
    EXPECT_EQ(push().conflicts, (Names{"b.txt", "dir/a.txt"}));
    EXPECT_EQ(wsl("cat " + outside + "/a.txt"), "keep");
    // Nor a folder elsewhere.
    EXPECT_NE(remote::push(host_->agent, "../x", kSourceArea, {}, sums_, kNever, {}).error, "");
    EXPECT_NE(remote::push(host_->agent, "proj", "../../x", {}, sums_, kNever, {}).error, "");
}

TEST_F(RemotePush, SomethingElseWhereAFolderIsNeededStopsItBeforeAnything) {
    local_.write("gone.txt", "g");
    local_.write("dir/a.txt", "a");
    ASSERT_EQ(push().error, "");
    // A new folder of ours has the name of a file made there; and one we sent became a file.
    there("echo mine > new && rm -r dir && echo mine > dir");
    fs::remove(local_.path() / "gone.txt");
    local_.write("new/x.txt", "x");
    EXPECT_EQ(push().conflicts, (Names{"dir/a.txt", "new/x.txt"}));
    EXPECT_EQ(there("cat gone.txt new dir"), "gmine\nmine") << "nothing was deleted either";
    there("rm new dir");
    EXPECT_EQ(push().error, "");
    EXPECT_EQ(there("cat dir/a.txt new/x.txt; ls"), "axdir\nnew");
}

TEST_F(RemotePush, AStoppedPushIsFinishedByTheNextOne) {
    for (int i = 0; i < 40; ++i) {
        local_.write("f" + std::to_string(i), std::string(200000, static_cast<char>('a' + i % 26)));
    }
    std::string error;
    const FileList list = filesOf(local_.path(), nullptr, kNever, error);
    std::atomic<bool> cancel{false};
    const PushResult stopped = remote::push(host_->agent, "proj", kSourceArea, list.files, sums_, cancel, [&cancel](std::size_t done, std::size_t) { cancel = done == 10; });
    EXPECT_EQ(stopped.error, "stopped");
    EXPECT_EQ(there("ls -a | grep -c codetools-new || true"), "0");
    // Even what was edited meanwhile: the host's copy is as we left it.
    local_.write("f0", "edited");
    PushResult result = push();
    EXPECT_EQ(result.error, "");
    EXPECT_LT(result.sent.size(), 40u);
    EXPECT_EQ(there("ls | wc -l && cat f0"), "40\nedited");

    // And when the connection goes.
    local_.write("f1", "edited");
    host_.reset();
    host_ = std::make_unique<Connected>(wslHost(), home_.folder());
    ASSERT_TRUE(host_->started());
    result = push();
    EXPECT_EQ(result.error, "");
    EXPECT_EQ(result.sent, (Names{"f1"}));
}

TEST_F(RemotePush, ScriptsWithWindowsLineEndsAreTold) {
    local_.write("good.sh", "#!/bin/sh\n");
    local_.write("bad.sh", "#!/bin/sh\r\necho\r\n");
    const PushResult result = push();
    ASSERT_EQ(result.notes.size(), 1u);
    EXPECT_NE(result.notes[0].find("bad.sh"), std::string::npos);
    EXPECT_EQ(result.notes[0].find("good.sh"), std::string::npos);
}

namespace {

struct Finished {
    int code = -2;
    std::string problem;
    std::vector<std::string> lines;
};

} // namespace

TEST_F(RemotePush, AProgramOnTheHostIsUsedLikeOneHere) {
    const auto run = [this](const HostProcessOptions& options) {
        Finished result;
        HostProcess process;
        std::string error;
        EXPECT_TRUE(process.start(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent), options, [&](const std::string& line) { result.lines.push_back(line); },
                                  [&](int code, const std::string& problem) { result.code = code; result.problem = problem; }, error)) << error;
        process.wait();
        return result;
    };
    HostProcessOptions options;
    options.cwd = home_.folder();
    options.env = {{"EXTRA", "a \"b\""}};
    options.args = {"sh", "-c", "pwd; echo \"$EXTRA|$1\"; echo oops >&2; printf last; exit 7", "sh", "two words"};
    Finished result = run(options);
    EXPECT_EQ(result.code, 7);
    EXPECT_EQ(result.problem, "");
    std::sort(result.lines.begin(), result.lines.end());
    EXPECT_EQ(result.lines, (Names{home_.folder(), "a \"b\"|two words", "last", "oops"}));
    options.args = {"/no/such/program"};
    result = run(options);
    EXPECT_NE(result.problem, "");

    // Stopped with what it started; then one that is still running when the connection goes.
    std::atomic<int> code{0};
    std::atomic<bool> lost{false};
    std::string error;
    HostProcess process;
    const auto agent = std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent);
    options.args = {"sh", "-c", "sleep 4321 & sleep 4321"};
    ASSERT_TRUE(process.start(agent, options, {}, [&](int c, const std::string&) { code = c; }, error));
    process.kill();
    process.wait();
    EXPECT_EQ(code, build::Process::kKilledExitCode);
    ASSERT_TRUE(process.start(agent, options, {}, [&](int, const std::string& problem) { lost = !problem.empty(); }, error));
    host_->agent.stop();
    process.wait();
    EXPECT_TRUE(lost);
    EXPECT_FALSE(process.start(agent, options, {}, {}, error));
    EXPECT_EQ(error, "not connected");
}

// "a bob program built here runs on the host": bobc on Windows makes it, with a module, and nothing is built there.
TEST_F(RemotePush, ABobProgramBuiltHereRunsThere) {
    const fs::path root = fs::path(BOB_TEST_ROOT) / "out" / "build";
    if (!fs::exists(root / "x64-release" / "bin" / "bobc.exe") || !fs::exists(root / "linux-release" / "lib" / "libbobrt.a")) {
        GTEST_SKIP() << "no built bobc with its runtime for Linux under " << BOB_TEST_ROOT;
    }
    local_.write("bob.json5", "{ bobc: \"" + (root / "x64-release" / "bin" / "bobc.exe").generic_u8string() + "\", modules: [\"lib\"], targets: [{ name: \"hello\", main: \"hello.bob\", system: \"linux\" }] }");
    local_.write("lib/greet.bob", "module greet, 1.0.0\n{\n    interface {\n        msg twice: (n: int64) -> int64 { return n * 2; }\n    }\n}\n");
    local_.write("hello.bob", "program hello, 0.1.0\nimport greet, 1.0;\n{\n    msg main: (args: array) -> int32 {\n"
                              "        Console printLine: \"twice 21 is \" + (greet twice: 21) printString;\n        return 5;\n    }\n}\n");
    build::BuildSession session;
    session.setFolder(local_.path());
    std::string error;
    ASSERT_TRUE(session.start(build::Action::Build, "hello", error)) << error;
    ASSERT_TRUE(session.waitIdle(std::chrono::seconds(60)));
    ASSERT_TRUE(session.status().succeeded) << session.status().summary;
    const fs::path exe = session.outputOf("hello");
    const std::optional<Program> program = readProgram(exe);
    ASSERT_TRUE(program) << exe;
    EXPECT_EQ(program->machine, "x86_64");
    EXPECT_NE(program->glibc, "");

    const PushResult sent = remote::push(host_->agent, "proj", "run/hello", {{"hello", exe, true}}, sums_, kNever, {});
    ASSERT_EQ(sent.error, "");
    Finished result;
    HostProcessOptions options;
    options.cwd = home_.folder() + "/.codetools/work/proj/run/hello";
    options.args = {options.cwd + "/hello"};
    HostProcess process;
    ASSERT_TRUE(process.start(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent), options, [&](const std::string& line) { result.lines.push_back(line); },
                              [&](int code, const std::string& problem) { result.code = code; result.problem = problem; }, error)) << error;
    process.wait();
    EXPECT_EQ(result.problem, "");
    EXPECT_EQ(result.code, 5);
    EXPECT_EQ(result.lines, (Names{"twice 21 is 42"}));
}

TEST(RemoteElf, SaysWhatAProgramNeeds) {
    NEEDS_AGENT();
    const fs::path agent = fs::path(AGENT_PROGRAMS) / "codetools_agent-linux-x86_64";
    const std::optional<Program> own = readProgram(agent);
    ASSERT_TRUE(own);
    EXPECT_EQ(own->machine, "x86_64");
    EXPECT_EQ(own->interpreter, "") << "static";
    EXPECT_EQ(own->glibc, "");

    const Folder f("elf");
    const std::string folder = wsl("wslpath -u '" + f.path().generic_string() + "'");
    ASSERT_EQ(wsl("cp /bin/ls " + folder + "/ls && echo done"), "done");
    const std::optional<Program> ls = readProgram(f.path() / "ls");
    ASSERT_TRUE(ls);
    EXPECT_NE(ls->interpreter.find("ld-linux"), std::string::npos);
    EXPECT_EQ(ls->glibc.rfind("2.", 0), 0u) << ls->glibc;

    f.write("text", "hello");
    EXPECT_FALSE(readProgram(f.path() / "text"));
    EXPECT_FALSE(readProgram(f.path() / "none"));

    // Cut off or damaged anywhere: an answer, and no crash.
    std::ifstream in(f.path() / "ls", std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    for (std::size_t i = 0; i < 64; ++i) {
        f.write("cut", bytes.substr(0, i * bytes.size() / 64));
        readProgram(f.path() / "cut");
        std::string damaged = bytes;
        for (std::size_t k = 0; k < 40; ++k) {
            damaged[4 + (i * 7919 + k * 104729) % 4000] = static_cast<char>(0xff);
        }
        f.write("bad", damaged);
        readProgram(f.path() / "bad");
    }
}

TEST(RemoteElf, AProgramThatCantRunThereIsRefused) {
    HostInfo host;
    host.system = "Linux";
    host.machine = "x86_64";
    host.libc = "glibc 2.31";
    Program program{"x86_64", "/lib64/ld-linux-x86-64.so.2", "2.31"};
    EXPECT_EQ(cannotRun(program, host), "");
    program.glibc = "2.4";
    EXPECT_EQ(cannotRun(program, host), "") << "not 2.40";
    program.glibc = "2.34";
    EXPECT_NE(cannotRun(program, host).find("glibc 2.34 or later"), std::string::npos);
    host.libc = "";
    EXPECT_NE(cannotRun(program, host), "") << "musl, or something else";
    EXPECT_EQ(cannotRun({"x86_64", "", ""}, host), "") << "static";
    EXPECT_EQ(cannotRun({"x86_64", "/lib/ld-musl-x86_64.so.1", ""}, host), "");
    EXPECT_NE(cannotRun({"aarch64", "", ""}, host), "");
    host.system = "Darwin";
    EXPECT_NE(cannotRun({"x86_64", "", ""}, host), "");
}
