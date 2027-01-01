// agent_tests, on Linux: what is said to have changed in the user's folder (src/agent/watch.h).
#include "watch.h"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace agent;
namespace fs = std::filesystem;

namespace {

class AgentWatch : public testing::Test {
protected:
    void SetUp() override {
        std::string name = (fs::canonical(fs::temp_directory_path()) / "codetools-watch-XXXXXX").string();
        ASSERT_NE(::mkdtemp(name.data()), nullptr);
        base_ = name;
        root_ = base_ / "project";
        fs::create_directories(root_);
    }
    void TearDown() override {
        if (watcher_) {
            watcher_->stop();
            thread_.join();
        }
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    void put(const std::string& name, const std::string& text) const {
        fs::create_directories((root_ / name).parent_path());
        std::ofstream(root_ / name, std::ios::binary) << text;
    }
    bool git(const std::string& args) const {
        return std::system(("cd '" + root_.string() + "' && git -c user.name=t -c user.email=t@t " + args + " >/dev/null 2>&1").c_str()) == 0;
    }
    void watch(bool polling = false) {
        watcher_ = std::make_unique<FolderWatcher>(root_.string(), build::currentEnvironment(), polling);
        std::string error;
        const bool started = watcher_->start(error);
        thread_ = std::thread([this]() {
            std::vector<remote::Listed> changes;
            while (watcher_->next(changes)) {
                std::lock_guard<std::mutex> lock(mutex_);
                ++batches_;
                for (const remote::Listed& file : changes) {
                    seen_[file.path] = static_cast<char>(file.kind);
                }
                changed_.notify_all();
            }
        });
        ASSERT_TRUE(started) << error;
    }
    // What was told since the last time, once all of `wanted` is in it: "f a.cpp, - b.cpp".
    std::string told(const std::string& wanted, std::chrono::milliseconds longest = std::chrono::seconds(8)) {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto text = [this]() {
            std::string all;
            for (const auto& [path, kind] : seen_) {
                all += (all.empty() ? "" : ", ") + std::string(1, kind) + " " + path;
            }
            return all;
        };
        changed_.wait_for(lock, longest, [&]() { return text() == wanted; });
        const std::string all = text();
        seen_.clear();
        return all;
    }
    std::size_t batches() {
        std::lock_guard<std::mutex> lock(mutex_);
        return batches_;
    }

    fs::path base_;
    fs::path root_;
    std::unique_ptr<FolderWatcher> watcher_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, char> seen_;
    std::size_t batches_ = 0;
};

constexpr std::chrono::milliseconds kNothing{600};

} // namespace

TEST_F(AgentWatch, FilesAndFoldersThatComeChangeAndGo) {
    put("a.cpp", "a");
    put("src/b.cpp", "b");
    fs::create_directories(root_ / "empty" / "deep");
    watch();
    ASSERT_FALSE(HasFatalFailure());
#ifdef __linux__
    EXPECT_EQ(watcher_->polling(), "");
#endif
    put("a.cpp", "a2");
    EXPECT_EQ(told("f a.cpp"), "f a.cpp");
    put("empty/deep/c.cpp", "c");
    EXPECT_EQ(told("f empty/deep/c.cpp"), "f empty/deep/c.cpp") << "a folder that was empty";
    ASSERT_EQ(std::system(("mkdir -p '" + root_.string() + "/x/y/z' && echo n > '" + root_.string() + "/x/y/z/n.cpp'").c_str()), 0);
    EXPECT_EQ(told("f x/y/z/n.cpp"), "f x/y/z/n.cpp");
    put("x/y/z/n.cpp", "again");
    EXPECT_EQ(told("f x/y/z/n.cpp"), "f x/y/z/n.cpp") << "the new folder is watched";
    fs::rename(root_ / "src", root_ / "lib");
    EXPECT_EQ(told("f lib/b.cpp, - src/b.cpp"), "f lib/b.cpp, - src/b.cpp");
    put("src/b.cpp", "new");
    put("lib/b.cpp", "moved and changed");
    EXPECT_EQ(told("f lib/b.cpp, f src/b.cpp"), "f lib/b.cpp, f src/b.cpp") << "both folders are watched";
    fs::remove_all(root_ / "x");
    EXPECT_EQ(told("- x/y/z/n.cpp"), "- x/y/z/n.cpp");
    fs::permissions(root_ / "a.cpp", fs::perms::owner_exec, fs::perm_options::add);
    EXPECT_EQ(told("x a.cpp"), "x a.cpp");
    put(".codetools-0123456789abcdef", "being written");
    EXPECT_EQ(told("nothing", kNothing), "");
}

TEST_F(AgentWatch, ABranchIsSwitchedAndWhatGitIgnoresIsNotTold) {
    if (!git("init -b main")) {
        GTEST_SKIP() << "no git";
    }
    put(".gitignore", "build/\n*.log\n");
    put("same.cpp", "same");
    for (int i = 0; i < 50; ++i) {
        put("old/f" + std::to_string(i) + ".cpp", "old");
    }
    ASSERT_TRUE(git("add -A") && git("commit -m one") && git("switch -c other") && git("rm -r old"));
    put("new.cpp", "new");
    ASSERT_TRUE(git("add -A") && git("commit -m two"));
    put("build/x/out.o", "o");
    watch();
    ASSERT_FALSE(HasFatalFailure());
    put("build/x/out.o", "o2");
    put("build/y/more.o", "o");
    put("a.log", "l");
    EXPECT_EQ(told("nothing", kNothing), "");
    EXPECT_EQ(batches(), 0u);

    ASSERT_TRUE(git("switch main"));
    std::string wanted = "- new.cpp";
    std::map<std::string, int> names;
    for (int i = 0; i < 50; ++i) {
        names["old/f" + std::to_string(i) + ".cpp"];
    }
    for (const auto& [name, nothing] : names) {
        wanted += ", f " + name;
    }
    EXPECT_EQ(told(wanted), wanted);
    put(".gitignore", "*.log\n");
    EXPECT_EQ(told("f .gitignore, f build/x/out.o, f build/y/more.o"), "f .gitignore, f build/x/out.o, f build/y/more.o");
    put("build/y/more.o", "watched now");
    EXPECT_EQ(told("f build/y/more.o"), "f build/y/more.o");
}

TEST_F(AgentWatch, WithoutTheSystemsHelpItListsAgainAndAgain) {
    put("a.cpp", "a");
    watch(true);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_NE(watcher_->polling(), "");
    put("a.cpp", "a2");
    put("b/c.cpp", "c");
    EXPECT_EQ(told("f a.cpp, f b/c.cpp"), "f a.cpp, f b/c.cpp");
}

TEST_F(AgentWatch, AFolderThatIsAwayForAMomentHasLostNothing) {
    put("a.cpp", "a");
    put("b.cpp", "b");
    watch();
    ASSERT_FALSE(HasFatalFailure());
    fs::rename(root_, base_ / "away");
    std::this_thread::sleep_for(kNothing);
    EXPECT_EQ(batches(), 0u);
    fs::rename(base_ / "away", root_);
    put("a.cpp", "a2");
    EXPECT_EQ(told("f a.cpp"), "f a.cpp");
    put("b.cpp", "b2");
    EXPECT_EQ(told("f b.cpp"), "f b.cpp") << "watched again";
}

TEST_F(AgentWatch, StopsAtOnce) {
    put("a.cpp", "a");
    watch();
    ASSERT_FALSE(HasFatalFailure());
    const auto began = std::chrono::steady_clock::now();
    watcher_->stop();
    thread_.join();
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::seconds(1));
    watcher_.reset();
}
