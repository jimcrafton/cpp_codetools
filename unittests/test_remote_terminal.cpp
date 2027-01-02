// remote::HostTerminal with the real agent in WSL, without a debugger (test_remote_debug.cpp has those).
#include "remotehost.h"
#include "remotescreen.h"

#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace remotehost;

namespace {

HostProcessOptions shell(const std::string& script) {
    HostProcessOptions out;
    out.args = {"sh", "-c", script};
    out.cwd = "/tmp";
    out.env = {{"GIVEN", "a value"}};
    return out;
}

class RemoteTerminal : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        home_ = std::make_unique<Home>();
        host_ = std::make_unique<Connected>(wslHost(), home_->folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
    }
    std::unique_ptr<Home> home_;
    std::unique_ptr<Connected> host_;
    std::string error_;
};

} // namespace

TEST_F(RemoteTerminal, AProgramIsTypedToAndToldTheSize) {
    Screen screen(host_->agent);
    ASSERT_TRUE(screen.terminal->start(shell("pwd; echo \"$GIVEN $TERM\"; stty size; read name; echo \"hello $name\"; stty size; exit 5"), error_)) << error_;
    EXPECT_TRUE(screen.has("25 100")) << screen.text;
    EXPECT_NE(screen.text.find("/tmp\r\na value xterm-256color"), std::string::npos) << screen.text;
    EXPECT_TRUE(screen.terminal->running());
    screen.terminal->resize({80, 40});
    screen.terminal->type("Zo\xC3\xAB\r");
    EXPECT_EQ(screen.end().value_or(-1), 5);
    EXPECT_NE(screen.text.find("hello Zo\xC3\xAB\r\n40 80"), std::string::npos) << screen.text;
    EXPECT_FALSE(screen.terminal->running());
    EXPECT_FALSE(screen.terminal->start(shell("true"), error_)) << "one program for each";
}

TEST_F(RemoteTerminal, ALongPasteArrivesWhole) {
    Screen screen(host_->agent);
    ASSERT_TRUE(screen.terminal->start(shell("stty raw -echo; echo ready; head -c 60000 | { sha256sum 2>/dev/null || shasum -a 256; }"), error_)) << error_;
    ASSERT_TRUE(screen.has("ready"));
    std::string text;
    while (text.size() < 60000) {
        text += "\xE2\x82\xAC\x1b\"\\x\r";
    }
    text.resize(60000 - 60000 % 8);
    text.resize(60000, '.');
    screen.terminal->type(text);
    EXPECT_EQ(screen.end().value_or(-1), 0);
    EXPECT_NE(screen.text.find(remote::Sha256::of(text)), std::string::npos) << screen.text;
}

// As keys are: a message for each character.
TEST_F(RemoteTerminal, SingleCharactersArriveAsTheyAreAndInOrder) {
    std::string all;
    for (char c = 33; c < 127; ++c) {
        all += c;
    }
    Screen screen(host_->agent);
    ASSERT_TRUE(screen.terminal->start(shell("stty -echo; echo ready; for i in 1 2 3 4 5; do IFS= read -r line; echo \"[$line]\"; done"), error_)) << error_;
    ASSERT_TRUE(screen.has("ready"));
    for (int i = 0; i < 5; ++i) {
        for (const char c : all + "Jo\r") {
            screen.terminal->type(std::string(1, c));
        }
    }
    EXPECT_EQ(screen.end().value_or(-1), 0);
    std::string wanted;
    for (int i = 0; i < 5; ++i) {
        wanted += "[" + all + "Jo]\r\n";
    }
    EXPECT_NE(screen.text.find(wanted), std::string::npos) << screen.text;
}

TEST_F(RemoteTerminal, WhatCanNotStartSaysWhyOnTheScreen) {
    Screen screen(host_->agent);
    HostProcessOptions options = shell("");
    options.args = {"/nosuch/program"};
    ASSERT_TRUE(screen.terminal->start(options, error_)) << error_;
    EXPECT_EQ(screen.end().value_or(0), build::Process::kKilledExitCode);
    EXPECT_NE(screen.text.find("cannot start /nosuch/program"), std::string::npos) << screen.text;
}

TEST_F(RemoteTerminal, ClosingItEndsAFloodNobodyReads) {
    std::atomic<bool> closing{false};
    std::size_t got = 0;
    HostTerminal terminal(std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent));
    int code = 0;
    terminal.show({}, [&](std::string_view bytes, bool) {
        got += bytes.size();
        while (!closing) {   // a screen that has no room
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }, [&](int exitCode) { code = exitCode; });
    ASSERT_TRUE(terminal.start(shell("exec yes codetools-flood"), error_)) << error_;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    // Others go on.
    Screen other(host_->agent);
    ASSERT_TRUE(other.terminal->start(shell("echo fine"), error_)) << error_;
    EXPECT_EQ(other.end().value_or(-1), 0);
    closing = true;
    terminal.close();
    EXPECT_EQ(code, build::Process::kKilledExitCode);
    EXPECT_GT(got, 0u);
    for (int i = 0; i < 40 && !wsl("pgrep -f 'yes codetools-[f]lood'").empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EXPECT_EQ(wsl("pgrep -f 'yes codetools-[f]lood'"), "");
}

TEST_F(RemoteTerminal, TheConnectionsEndIsItsEnd) {
    Screen screen(host_->agent);
    ASSERT_TRUE(screen.terminal->start(shell("echo ready; sleep 1000"), error_)) << error_;
    ASSERT_TRUE(screen.has("ready"));
    host_->agent.stop();
    EXPECT_EQ(screen.end().value_or(0), build::Process::kKilledExitCode);
    EXPECT_NE(screen.text.find("the connection was lost"), std::string::npos) << screen.text;
    Screen late(host_->agent);
    EXPECT_FALSE(late.terminal->start(shell("true"), error_));
    EXPECT_EQ(error_, "not connected");
    EXPECT_EQ(late.end().value_or(0), build::Process::kKilledExitCode);
}
