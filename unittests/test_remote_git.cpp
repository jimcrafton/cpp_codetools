// git on a host (docs/remote-host-plan.md, RH-6e), in WSL: what the IDE asks runs nothing the repository names, what the user does is done there,
// and what git and ssh ask comes here.
#include "remotehost.h"
#include "tempfolder.h"

#include <git/conflicts.h>
#include <git/history.h>
#include <git/repository.h>
#include <git/status.h>
#include <remote/git.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace remote;
using namespace remotehost;

namespace {

class RemoteGit : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        if (wsl("command -v git").empty()) {
            GTEST_SKIP() << "no git in WSL";
        }
        host_ = std::make_unique<Connected>(wslHost(), home_.folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
        path_ = home_.folder() + "/project";
        wsl("mkdir " + path_ + " && cd " + path_ + " && git init -q -b main && git config user.name Me && git config user.email me@here && printf 'one\\n' > a.txt && git add -A && git commit -qm one");
        // Not freed by it: the connection is the test's.
        runner_ = std::make_shared<HostGit>(std::shared_ptr<Agent>(&host_->agent, [](Agent*) {}));
    }
    void TearDown() override {
        client_.reset();
        runner_.reset();
    }
    std::string there(const std::string& script) { return wsl("cd " + path_ + " && " + script); }
    git::Client& client() {
        if (client_ == nullptr) {
            std::string version;
            const git::Found found = git::findRepository(*runner_, path_, copy_.path(), version);
            EXPECT_TRUE(found.found) << found.problem;
            EXPECT_EQ(version.rfind("git version ", 0), 0u) << version;
            client_ = std::make_unique<git::Client>(runner_, found.repository);
        }
        return *client_;
    }
    std::string status() {
        const git::Output output = client().query(git::statusArguments());
        git::Status status;
        EXPECT_TRUE(output.ok() && git::parseStatus(output.out, status)) << output.err;
        std::string text = status.branch + ":";
        for (const git::StatusEntry& entry : status.entries) {
            text += " " + std::string(1, entry.staged) + std::string(1, entry.unstaged) + entry.path;
        }
        return text;
    }

    const Home home_;
    const TempFolder copy_{"codetools_remote_git"};
    std::unique_ptr<Connected> host_;
    std::string path_;
    std::shared_ptr<HostGit> runner_;
    std::unique_ptr<git::Client> client_;
};

} // namespace

TEST_F(RemoteGit, ChangesCommitsAndHistory) {
    EXPECT_EQ(client().repository().there.root, path_);
    EXPECT_EQ(client().repository().there.gitDir, path_ + "/.git");
    EXPECT_EQ(client().repository().there.commonDir, path_ + "/.git");
    there("printf 'two\\n' > a.txt && printf 'new\\n' > \\\"with space.txt\\\"");
    EXPECT_EQ(status(), "main: .Ma.txt ..with space.txt");
    ASSERT_TRUE(client().act({"--literal-pathspecs", "add", "-A", "--", "with space.txt"}).ok());
    EXPECT_EQ(status(), "main: .Ma.txt A.with space.txt");
    git::ActOptions options;
    options.input = "two, \xC3\xBC\n\nwith a body\n";
    const git::Output made = client().act({"commit", "-F", "-"}, options);
    EXPECT_TRUE(made.ok()) << made.err;
    EXPECT_EQ(status(), "main: .Ma.txt");
    EXPECT_EQ(there("git log -1 --format=%s"), "two, \xC3\xBC");
    EXPECT_EQ(client().blob("HEAD:a.txt").out, "one\n");
    EXPECT_EQ(git::readHistory(client(), 10).commits.size(), 2u);
    const git::RepositoryInfo info = git::readRepository(client());
    EXPECT_EQ(info.userName, "Me");
    EXPECT_TRUE(info.ownName);
    EXPECT_FALSE(info.merging);
    EXPECT_EQ(info.worktrees.size(), 1u);
    const git::Output bad = client().query({"no-such-command"});
    EXPECT_TRUE(bad.started);
    EXPECT_NE(bad.exitCode, 0);
    EXPECT_NE(bad.err.find("no-such-command"), std::string::npos);
}

TEST_F(RemoteGit, WhatTheRepositoryNamesIsNotRun) {
    const std::string mark = home_.folder() + "/ran";
    copy_.write("set.sh", "git config core.hooksPath hooks\nprintf '*.txt filter=evil\\n' > .gitattributes\ngit add .gitattributes\ngit commit -qm attributes\n"
                          "for key in filter.evil.clean filter.evil.smudge core.fsmonitor core.pager diff.external core.sshCommand; do\n"
                          "    git config $key \"sh -c 'echo $key >> " + mark + "; cat'\"\ndone\n"
                          "mkdir hooks\nprintf '#!/bin/sh\\necho hook >> " + mark + "\\n' > hooks/post-index-change\nchmod +x hooks/post-index-change\n");
    there("sh $(wslpath -u '" + copy_.path().generic_u8string() + "/set.sh')");
    ASSERT_NE(there("git config filter.evil.clean"), "");
    wsl("rm -f " + mark + "; touch -d yesterday " + path_ + "/a.txt");
    EXPECT_EQ(client().config().filters, std::vector<std::string>{"evil"});
    EXPECT_TRUE(client().filtersOff());
    status();
    client().query(git::diffArguments());
    EXPECT_EQ(client().blob("HEAD:a.txt").out, "one\n");
    git::readRepository(client());
    EXPECT_EQ(wsl("cat " + mark + " 2>/dev/null"), "");
    // Trusted, its filters do.
    client().setTrusted(true);
    client().blob("HEAD:a.txt");
    EXPECT_EQ(wsl("cat " + mark + " 2>/dev/null"), "filter.evil.smudge");
}

TEST_F(RemoteGit, AMergeThatStopsIsSeen) {
    there("git switch -qc other && printf 'theirs\\n' > a.txt && git commit -qam theirs && git switch -q main && printf 'mine\\n' > a.txt && git commit -qam mine");
    EXPECT_EQ(git::readMergeState(client(), "main").kind, git::MergeState::Kind::None);
    EXPECT_FALSE(client().act({"merge", "--no-edit", "--", "other"}).ok());
    const git::MergeState state = git::readMergeState(client(), "main");
    EXPECT_EQ(state.kind, git::MergeState::Kind::Merge);
    EXPECT_EQ(state.mine, "main");
    EXPECT_EQ(state.theirs, "other");
    EXPECT_EQ(state.theirsSubject, "theirs");
    EXPECT_NE(state.message.find("Merge branch 'other'"), std::string::npos) << state.message;
    EXPECT_TRUE(git::readRepository(client()).merging);
    EXPECT_TRUE(client().act({"merge", "--abort"}).ok());
    EXPECT_EQ(status(), "main:");
}

TEST_F(RemoteGit, OnlyTheTopOfARepository) {
    there("mkdir sub");
    std::string version;
    const git::Found below = git::findRepository(*runner_, path_ + "/sub", copy_.path(), version);
    EXPECT_FALSE(below.found);
    EXPECT_NE(below.problem.find("the repository's top is " + path_), std::string::npos) << below.problem;
    const git::Found none = git::findRepository(*runner_, home_.folder(), copy_.path(), version);
    EXPECT_FALSE(none.found);
    EXPECT_EQ(none.problem, "");
}

// Git asks for a name and a password, and ssh for a key's passphrase.
TEST_F(RemoteGit, QuestionsComeHereAndOnlyTheirAnswerGoesBack) {
    std::vector<std::string> asked;
    git::ActOptions options;
    options.ask = [&asked](const std::string& prompt) -> std::optional<std::string> {
        asked.push_back(prompt);
        return prompt.rfind("Username", 0) == 0 ? "m\xC3\xBC\"ller" : "pass \\ 'word'";
    };
    options.input = "protocol=https\nhost=nowhere.invalid\n\n";
    const git::Output filled = client().act({"-c", "credential.helper=", "credential", "fill"}, options);
    EXPECT_TRUE(filled.ok()) << filled.err;
    ASSERT_EQ(asked.size(), 2u);
    EXPECT_EQ(asked[0], "Username for 'https://nowhere.invalid': ");
    EXPECT_NE(asked[1].find("Password for 'https://m"), std::string::npos) << asked[1];
    EXPECT_NE(filled.out.find("password=pass \\ 'word'\n"), std::string::npos);
    EXPECT_NE(filled.out.find("username=m\xC3\xBC\"ller\n"), std::string::npos);

    options.ask = [](const std::string&) { return std::optional<std::string>(); };
    EXPECT_FALSE(client().act({"-c", "credential.helper=", "credential", "fill"}, options).ok()) << "the user doesn't say";
    options.ask = nullptr;
    EXPECT_FALSE(client().act({"-c", "credential.helper=", "credential", "fill"}, options).ok()) << "nobody to ask";

    EXPECT_EQ(wsl("ls " + home_.folder() + "/.codetools/agent | grep ask-"), "") << "the sockets are gone";
}

TEST_F(RemoteGit, APushWithAKeyThatHasAPassphrase) {
    if (wsl("test -x $HOME/.cache/codetools-tests/sshd/root/usr/sbin/sshd && echo yes") != "yes") {
        GTEST_SKIP() << wslssh::Host::kMissing;
    }
    copy_.write("remote.sh", wslssh::remoteOverSsh(home_.folder() + "/ssh", "opensesame"));
    there("sh $(wslpath -u '" + copy_.path().generic_u8string() + "/remote.sh')");
    ASSERT_NE(there("git remote"), "");
    std::vector<std::string> asked;
    git::ActOptions options;
    std::string answer = "wrong";
    options.ask = [&](const std::string& prompt) {
        asked.push_back(prompt);
        return std::optional<std::string>(prompt.find("(yes/no") != std::string::npos ? "yes" : answer);
    };
    const std::vector<std::string> push = {"push", "--set-upstream", "origin", "main"};
    EXPECT_FALSE(client().act(push, options).ok());
    ASSERT_GE(asked.size(), 2u);
    EXPECT_NE(asked[0].find("authenticity of host"), std::string::npos) << asked[0];
    EXPECT_NE(asked[1].find("passphrase"), std::string::npos) << asked[1];
    asked.clear();
    answer = "opensesame";
    const git::Output pushed = client().act(push, options);
    EXPECT_TRUE(pushed.ok()) << pushed.err;
    ASSERT_EQ(asked.size(), 1u);
    EXPECT_NE(asked[0].find("passphrase"), std::string::npos) << asked[0];
    EXPECT_EQ(wsl("git -C " + home_.folder() + "/ssh/server.git log -1 --format=%s main"), "one");
    EXPECT_EQ(pushed.err.find("opensesame"), std::string::npos);
    EXPECT_EQ(wsl("ls " + home_.folder() + "/.codetools/agent | grep ask-"), "") << "the sockets are gone";
}

TEST_F(RemoteGit, WhatChangesInTheRepositoryIsTold) {
    std::atomic<int> changes{0};
    std::string error;
    ASSERT_TRUE(runner_->watch(client().repository(), [&changes]() { ++changes; }, error)) << error;
    const auto told = [&changes]() {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (changes == 0 && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return changes.exchange(0) > 0;
    };
    there("git commit -q --allow-empty -m two");
    EXPECT_TRUE(told());
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    changes = 0;
    status();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_EQ(changes, 0) << "asking isn't a change";
    EXPECT_FALSE(runner_->watch(client().repository(), []() {}, error));
}

TEST_F(RemoteGit, StoppingEndsWhatRuns) {
    client().config();
    std::atomic<bool> started{false};
    std::shared_ptr<git::RunningThere> running;
    git::ActOptions options;
    options.startedThere = [&](std::shared_ptr<git::RunningThere> there) {
        running = std::move(there);
        started = true;
    };
    const auto run = [&]() {
        started = false;
        return std::thread([&]() {
            const git::Output output = client().act({"-c", "alias.wait=!sleep 54321", "wait"}, options);
            EXPECT_FALSE(output.ok());
        });
    };
    const auto wait = [&started]() {
        while (!started) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    };
    std::thread one = run();
    wait();
    running->kill();
    one.join();
    std::thread two = run();
    wait();
    client().stop();
    two.join();
    EXPECT_EQ(client().query({"status"}).err, "stopped");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(wsl("pgrep -fx 'sleep 54321'"), "");
}

TEST_F(RemoteGit, ALostConnectionAndTooMuchAtOnce) {
    client().config();
    const std::vector<std::string> many(5000, "a/long/name/of/a/file.txt");
    EXPECT_NE(client().act(many).err.find("too many files"), std::string::npos);
    EXPECT_TRUE(client().query({"status"}).ok()) << "the connection is as it was";
    std::thread ends([this]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        host_->agent.stop();
    });
    const git::Output output = client().act({"-c", "alias.wait=!sleep 20", "wait"});
    EXPECT_FALSE(output.ok());
    ends.join();
    EXPECT_FALSE(client().query({"status"}).ok());
}
