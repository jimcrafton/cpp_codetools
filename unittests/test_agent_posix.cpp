// build::Process on Linux and macOS (process_posix.cpp), and the agent's environment. Built and run on that side: src/agent/build.sh <folder> tests.
#include <build/process.h>
#include <jobs.h>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <csignal>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/types.h>
#include <unistd.h>

using namespace build;

namespace {

ProcessOptions shell(const std::string& script) {
    ProcessOptions options;
    options.args = {"sh", "-c", script};
    return options;
}

bool gone(pid_t pid) {
    for (int i = 0; i < 200; ++i) {
        if (::kill(pid, 0) != 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

struct Lines {
    std::mutex mutex;
    std::vector<std::string> all;
    LineHandler handler() {
        return [this](const std::string& line) {
            std::lock_guard<std::mutex> lock(mutex);
            all.push_back(line);
        };
    }
    std::string wait(std::size_t index) {
        for (int i = 0; i < 500; ++i) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (all.size() > index) {
                    return all[index];
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return {};
    }
};

} // namespace

TEST(PosixProcess, LinesTheExitCodeTheFolderAndTheEnvironment) {
    ProcessOptions options = shell("pwd; echo \"$ONE\"; echo err >&2; printf last; exit 3");
    options.cwd = "/usr";
    options.env = currentEnvironment();
    (*options.env)["ONE"] = "a b";
    std::vector<std::string> lines;
    std::string error;
    EXPECT_EQ(runAndCapture(options, lines, error), 3) << error;
    EXPECT_EQ(lines, (std::vector<std::string>{"/usr", "a b", "err", "last"}));

    lines.clear();
    EXPECT_EQ(runAndCapture(shell("kill -SEGV $$"), lines, error), 128 + SIGSEGV);
}

TEST(PosixProcess, WhatCannotStartIsAnError) {
    std::vector<std::string> lines;
    std::string error;
    ProcessOptions options;
    options.args = {"no-such-program-here"};
    EXPECT_EQ(runAndCapture(options, lines, error), -1);
    EXPECT_NE(error.find("no-such-program-here"), std::string::npos);
    options.args = {"/etc/passwd"};
    EXPECT_EQ(runAndCapture(options, lines, error), -1);
    options = shell("true");
    options.cwd = "/no/such/folder";
    EXPECT_EQ(runAndCapture(options, lines, error), -1);
}

TEST(PosixProcess, KillEndsWhatItStartedAndWhatLeftTheGroup) {
#ifdef __APPLE__
    constexpr const char* kSetsid = "perl -e 'use POSIX; POSIX::setsid(); exec @ARGV'";   // a Mac has no such program
#else
    constexpr const char* kSetsid = "setsid";
#endif
    Lines lines;
    Process process;
    std::string error;
    int code = 0;
    // The second one is in a session of its own, and its parent is gone.
    ASSERT_TRUE(process.start(shell("sleep 1000 & echo $!; (" + std::string(kSetsid) + " sh -c 'echo $$; exec sleep 1000' &); sleep 1000"), lines.handler(), [&code](int c) { code = c; }, error)) << error;
    const pid_t child = std::atoi(lines.wait(0).c_str());
    const pid_t away = std::atoi(lines.wait(1).c_str());
    ASSERT_GT(child, 0);
    ASSERT_GT(away, 0);
    EXPECT_TRUE(process.contains(static_cast<unsigned long>(child)));
    EXPECT_FALSE(process.contains(static_cast<unsigned long>(::getpid())));
    process.kill();
    process.wait();
    EXPECT_EQ(code, Process::kKilledExitCode);
    EXPECT_TRUE(gone(child));
#ifdef __linux__
    EXPECT_TRUE(gone(away));
#endif
    ::kill(away, SIGKILL);
}

// As ninja does with each command it runs; and what started it is killed first.
TEST(PosixProcess, KillEndsWhatHasAGroupOfItsOwn) {
    Lines lines;
    Process process;
    std::string error;
    ASSERT_TRUE(process.start(shell("perl -e 'setpgrp(0, 0); exec @ARGV' sh -c 'sleep 1000 & echo $!; echo $$; wait' & wait"), lines.handler(), {}, error)) << error;
    const pid_t inner = std::atoi(lines.wait(0).c_str());
    const pid_t outer = std::atoi(lines.wait(1).c_str());
    ASSERT_GT(inner, 0);
    ASSERT_GT(outer, 0);
    EXPECT_EQ(::getpgid(inner), outer);
    EXPECT_TRUE(process.contains(static_cast<unsigned long>(inner)));
    process.kill();
    process.wait();
    EXPECT_TRUE(gone(inner));
    EXPECT_TRUE(gone(outer));
}

TEST(PosixProcess, AHelperLeftRunningDoesNotKeepTheRunGoing) {
    const auto began = std::chrono::steady_clock::now();
    std::vector<std::string> lines;
    std::string error;
    EXPECT_EQ(runAndCapture(shell("sleep 1000 & echo $!"), lines, error), 0);
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(5));
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_TRUE(gone(std::atoi(lines[0].c_str())));
}

TEST(PosixProcess, InputAndBothOutputsAreBytes) {
    ProcessOptions options = shell("cat; printf 'e\\001' >&2");
    options.input = true;
    std::string out;
    std::string err;
    options.rawOutput = [&out](const char* data, std::size_t size) { out.append(data, size); };
    options.rawErrors = [&err](const char* data, std::size_t size) { err.append(data, size); };
    Process process;
    std::string error;
    ASSERT_TRUE(process.start(options, {}, {}, error)) << error;
    std::string big;
    for (int i = 0; i < 300000; ++i) {
        big += static_cast<char>(i % 251);
    }
    EXPECT_TRUE(process.write(big));
    process.closeInput();
    process.wait();
    EXPECT_EQ(out, big);
    EXPECT_EQ(err, std::string("e\1", 2));
    EXPECT_FALSE(process.write("late"));
}

struct Screen {
    std::mutex mutex;
    std::string text;
    std::function<void(const char*, std::size_t)> handler() {
        return [this](const char* data, std::size_t size) {
            std::lock_guard<std::mutex> lock(mutex);
            text.append(data, size);
        };
    }
    bool has(const std::string& what) {
        for (int i = 0; i < 500; ++i) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (text.find(what) != std::string::npos) {
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
};

TEST(PosixProcess, InATerminalItReadsWhatIsTypedAndKnowsItsSize) {
    ProcessOptions options = shell("test -t 0 && test -t 1 && test -t 2 && echo all three; stty size; read name; echo \"hello $name\"; read more; stty size; exit 6");
    options.terminal = TerminalCells{101, 31};
    Screen screen;
    options.rawOutput = screen.handler();
    Process process;
    std::string error;
    int code = -1;
    ASSERT_TRUE(process.start(options, {}, [&code](int given) { code = given; }, error)) << error;
    EXPECT_TRUE(screen.has("all three")) << screen.text;
    EXPECT_TRUE(screen.has("31 101")) << screen.text;
    EXPECT_TRUE(process.write("you\r"));
    EXPECT_TRUE(screen.has("hello you")) << screen.text;
    EXPECT_TRUE(process.resize({90, 20}));
    EXPECT_TRUE(process.write("\r"));
    process.wait();
    EXPECT_NE(screen.text.find("20 90"), std::string::npos) << screen.text;
    EXPECT_EQ(code, 6);
    EXPECT_FALSE(process.resize({90, 20}));
    EXPECT_FALSE(process.write("late"));
}

TEST(PosixProcess, CtrlCInATerminalInterruptsTheProgram) {
    ProcessOptions options = shell("trap 'echo caught; exit 3' INT; echo ready; while true; do sleep 0.05; done");
    options.terminal = TerminalCells{};
    Screen screen;
    options.rawOutput = screen.handler();
    Process process;
    std::string error;
    int code = -1;
    ASSERT_TRUE(process.start(options, {}, [&code](int given) { code = given; }, error)) << error;
    ASSERT_TRUE(screen.has("ready")) << screen.text;
    EXPECT_TRUE(process.write("\x03"));
    process.wait();
    EXPECT_NE(screen.text.find("caught"), std::string::npos) << screen.text;
    EXPECT_EQ(code, 3);
}

TEST(PosixProcess, KillEndsAProgramInATerminalThatDoesNotRead) {
    ProcessOptions options = shell("echo ready; setsid sleep 1000 & sleep 1000");
    options.terminal = TerminalCells{};
    Screen screen;
    options.rawOutput = screen.handler();
    Process process;
    std::string error;
    int code = -1;
    ASSERT_TRUE(process.start(options, {}, [&code](int given) { code = given; }, error)) << error;
    ASSERT_TRUE(screen.has("ready")) << screen.text;
    std::thread writer([&process]() { process.write(std::string(1u << 20, 'x') + "\r"); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    process.kill();
    writer.join();
    process.wait();
    EXPECT_EQ(code, Process::kKilledExitCode);
}

TEST(PosixProcess, KillReleasesAWriteBlockedOnAFullPipe) {
    ProcessOptions options = shell("sleep 1000");
    options.input = true;
    Process process;
    std::string error;
    ASSERT_TRUE(process.start(options, {}, {}, error)) << error;
    std::thread writer([&process]() { EXPECT_FALSE(process.write(std::string(4u << 20, 'x'))); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    process.kill();
    writer.join();
}

TEST(PosixProcess, NoFileOfOursIsInherited) {
#ifdef __linux__
    // WSL gives every program a file of its own, so: as many as before.
    std::vector<std::string> before;
    std::vector<std::string> lines;
    std::string error;
    EXPECT_EQ(runAndCapture(shell("ls /proc/self/fd | wc -l"), before, error), 0);
    Lines held;
    ProcessOptions other = shell("sleep 1000");
    other.input = true;
    Process process;
    ASSERT_TRUE(process.start(other, held.handler(), {}, error)) << error;
    EXPECT_EQ(runAndCapture(shell("ls /proc/self/fd | wc -l"), lines, error), 0);
    EXPECT_EQ(lines, before);
#endif
}

TEST(Agent, TheLoginShellsPathIsUsed) {
    const Environment env = agent::loginEnvironment();
    ASSERT_TRUE(env.count("PATH"));
    EXPECT_EQ(env.at("PATH").front(), '/');
    EXPECT_FALSE(findOnPath("sh", env).empty());
    EXPECT_TRUE(findOnPath("no-such-program-here", env).empty());
}

TEST(AgentTools, LldbDapIsFoundWhereXcodeKeepsIt) {
    namespace fs = std::filesystem;
    std::string name = (fs::canonical(fs::temp_directory_path()) / "codetools-tools-XXXXXX").string();
    ASSERT_NE(::mkdtemp(name.data()), nullptr);
    const fs::path base = name;
    const fs::path xcode = base / "My Xcode.app" / "Contents" / "Developer";
    const auto program = [](const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << text;
        fs::permissions(file, fs::perms::owner_all);
    };
    program(xcode / "usr" / "bin" / "lldb-dap", "#!/bin/sh\n");
    program(xcode / "usr" / "bin" / "gdb", "#!/bin/sh\n");
    const Environment env{{"PATH", (base / "bin").string()}};
    EXPECT_EQ(agent::findTool("lldb-dap", env), fs::path()) << "no Xcode";
    program(base / "bin" / "xcode-select", "#!/bin/sh\n[ \"$1\" = -p ] && echo '" + xcode.string() + "'\n");
    EXPECT_EQ(agent::findTool("lldb-dap", env), xcode / "usr" / "bin" / "lldb-dap");
    EXPECT_EQ(agent::findTool("gdb", env), fs::path()) << "only the debugger it has";
    program(base / "bin" / "lldb-dap", "#!/bin/sh\n");
    EXPECT_EQ(agent::findTool("lldb-dap", env), base / "bin" / "lldb-dap") << "the PATH comes first";
    fs::remove(base / "bin" / "lldb-dap");
    program(base / "bin" / "xcode-select", "#!/bin/sh\nexit 2\n");
    EXPECT_EQ(agent::findTool("lldb-dap", env), fs::path());
    fs::remove_all(base);
}
