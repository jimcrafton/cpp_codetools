// agent_tests, on Linux: what is said to have changed in a repository (src/agent/gitwatch.h), and who may ask for a password (src/agent/ask.h).
#include "ask.h"
#include "gitwatch.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <sys/stat.h>
#include <unistd.h>

using namespace agent;
namespace fs = std::filesystem;

namespace {

class AgentGit : public testing::Test {
protected:
    void SetUp() override {
        std::string name = (fs::canonical(fs::temp_directory_path()) / "codetools-git-XXXXXX").string();
        ASSERT_NE(::mkdtemp(name.data()), nullptr);
        base_ = name;
        fs::create_directories(base_ / "project");
        if (!git("init -q -b main")) {
            GTEST_SKIP() << "no git";
        }
        put("a.txt", "one\n");
        ASSERT_TRUE(git("add a.txt") && git("commit -q -m one"));
    }
    void TearDown() override {
        if (watcher_) {
            watcher_->stop();
            thread_.join();
        }
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    void put(const std::string& name, const std::string& text) const { std::ofstream(base_ / "project" / name, std::ios::binary) << text; }
    bool git(const std::string& args) const {
        return std::system(("cd '" + (base_ / "project").string() + "' && git -c user.name=t -c user.email=t@t " + args + " >/dev/null 2>&1").c_str()) == 0;
    }
    void watch(bool polling = false) {
        watcher_ = std::make_unique<GitWatcher>(std::set<std::string>{(base_ / "project" / ".git").string()}, polling);
        std::string error;
        const bool started = watcher_->start(error);
        thread_ = std::thread([this]() {
            while (watcher_->next()) {
                std::lock_guard<std::mutex> lock(mutex_);
                ++changes_;
                changed_.notify_all();
            }
        });
        ASSERT_TRUE(started) << error;
    }
    bool told(std::chrono::milliseconds longest = std::chrono::seconds(8)) {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool any = changed_.wait_for(lock, longest, [this]() { return changes_ > 0; });
        // What one command does may come in two parts.
        while (any && changes_ > 0) {
            changes_ = 0;
            changed_.wait_for(lock, std::chrono::milliseconds(400), [this]() { return changes_ > 0; });
        }
        return any;
    }

    fs::path base_;
    std::unique_ptr<GitWatcher> watcher_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable changed_;
    int changes_ = 0;
};

} // namespace

TEST_F(AgentGit, CommitsBranchesAndTheStagingAreaAreSeen) {
    watch();
    put("a.txt", "two\n");
    EXPECT_FALSE(told(std::chrono::milliseconds(600))) << "a file of the project is the other watcher's";
    EXPECT_TRUE(git("add a.txt"));
    EXPECT_TRUE(told());
    EXPECT_TRUE(git("commit -q -m two"));
    EXPECT_TRUE(told());
    EXPECT_TRUE(git("branch topic/new/deep"));
    EXPECT_TRUE(told());
    EXPECT_TRUE(git("update-ref refs/heads/topic/new/deep HEAD~1"));
    EXPECT_TRUE(told()) << "in a folder that is new";
    EXPECT_TRUE(git("config some.thing else"));
    EXPECT_TRUE(told());
    EXPECT_TRUE(git("--no-optional-locks status"));
    EXPECT_FALSE(told(std::chrono::milliseconds(600))) << "asking changes nothing";
}

TEST_F(AgentGit, WithoutTheSystemsHelpItLooks) {
    watch(true);
    EXPECT_TRUE(git("branch other"));
    EXPECT_TRUE(told());
}

TEST_F(AgentGit, WhatIsNoRepositoryIsAnError) {
    std::string error;
    EXPECT_FALSE(GitWatcher({(base_ / "none").string()}).start(error));
    EXPECT_NE(error.find("none"), std::string::npos) << error;
    EXPECT_FALSE(GitWatcher({}).start(error));
}

TEST_F(AgentGit, OnlyTheCommandMayAsk) {
    // This program stands for codetools_agent where the socket goes; the command asks with a program that isn't ours, so nothing is answered here:
    // that a question does arrive is remote_tests' (RemoteGit).
    const std::string program = (base_ / "agent" / "id" / "codetools_agent").string();
    fs::create_directories(base_ / "agent" / "id");
    build::Process command;
    std::atomic<int> asked{0};
    Questions questions(command, [&](std::uint32_t, const std::string&) { ++asked; });
    build::Environment env = build::currentEnvironment();
    ASSERT_TRUE(questions.open(program, env));
    const std::string socket = env[kAskVariable];
    EXPECT_EQ(socket.rfind((base_ / "agent" / "ask-").string(), 0), 0u) << socket;
    struct stat info {};
    ASSERT_EQ(::stat(fs::path(socket).parent_path().c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0700u);
    EXPECT_EQ(env["GIT_ASKPASS"], program);
    EXPECT_EQ(askForThem(socket, "Password:"), 1) << "we are not what it started";
    EXPECT_EQ(asked, 0);
    questions.close();
    EXPECT_FALSE(fs::exists(fs::path(socket).parent_path()));
    EXPECT_EQ(askForThem(socket, "Password:"), 1);
    EXPECT_FALSE(Questions(command, {}).open("codetools_agent", env)) << "no full path";
}
