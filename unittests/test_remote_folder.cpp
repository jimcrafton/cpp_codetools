// remote/folder.h: the user's own folder on a host, through the real agent in WSL. What the agent does with the files: test_agent_folder.cpp.
#include "remotehost.h"

#include <remote/folder.h>
#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace remote;
using namespace remotehost;
using Is = HostFolder::Change::Is;
using Names = std::vector<std::string>;

TEST(HostFolderRules, WhatIsNoProjectsFolder) {
    for (const char* path : {"", "/", "home/me/x", "/home/me", "/home", "/home/me/.codetools/work/x", "/home/me/.ssh", "/home/me/p/.git", "/home/me/p/.git/hooks", "/etc/x", "/usr/local/x",
                             "/tmp", "/var", "/mnt", "/run/user", "/home/me/../you", "/home/me/x/"}) {
        EXPECT_NE(folderRefusal(path, "/home/me"), "") << path;
    }
    for (const char* path : {"/home/me/p", "/home/me/.config/x", "/home/you/p", "/tmp/x", "/mnt/d/code", "/var/www", "/work", "/run/media/me/disk", "/etcetera", "/home/me/x.git"}) {
        EXPECT_EQ(folderRefusal(path, "/home/me"), "") << path;
    }
    EXPECT_NE(folderRefusal("/root", "/root"), "");
    EXPECT_NE(folderRefusal("/work", ""), "");
}

TEST(HostFolderRules, WhatTheHostSaysIsChecked) {
    const std::string sum(64, 'a');
    Listed file;
    std::size_t at = 0;
    ASSERT_TRUE(Listed::read(Listed{Listed::Kind::Program, 12, "1-2-3-12", "a b/c d"}.text(), at, file));
    EXPECT_EQ(file.path, "a b/c d");
    EXPECT_EQ(file.size, 12u);
    EXPECT_EQ(file.kind, Listed::Kind::Program);
    ASSERT_TRUE(Listed::read(std::string("- 0 1-2 src/gone.cpp") + '\0', at = 0, file));
    EXPECT_EQ(file.kind, Listed::Kind::Gone);
    for (const char* bad : {"f 1 1 ../x", "f 1 1 /x", "f 1 1 ", "f 1 1", "f -1 1 x", "f 1 z x", "q 1 1 x", "f  1 x", "", "f 9999999999999999 1 x"}) {
        at = 0;
        EXPECT_FALSE(Listed::read(std::string(bad) + '\0', at, file)) << bad;
    }
    at = 0;
    EXPECT_FALSE(Listed::read("f 1 1 x", at, file)) << "no end";

    Fetched fetched;
    fetched.at = 3;
    fetched.size = 5;
    fetched.stamp = "1-2";
    fetched.sum = sum;
    Fetched back;
    at = 0;
    ASSERT_TRUE(Fetched::read(fetched.text(), at, back));
    EXPECT_EQ(back.at, 3u);
    EXPECT_EQ(back.sum, sum);
    fetched.error = "it is gone";
    at = 0;
    ASSERT_TRUE(Fetched::read(fetched.text(), at, back));
    EXPECT_EQ(back.error, "it is gone");
    EXPECT_EQ(back.size, 0u);
    for (const std::string& bad : Names{"x 1 1 1 " + sum.substr(1), "x 1 1 " + sum, "! 1 ", "! x y", "? 1 1 1 " + sum}) {
        at = 0;
        EXPECT_FALSE(Fetched::read(bad + '\0', at, back)) << bad;
    }
}

class RemoteFolder : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        host_ = std::make_unique<Connected>(wslHost(), home_.folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
        path_ = home_.folder() + "/project";
        wsl("mkdir " + path_);
    }
    std::string there(const std::string& script) { return wsl("cd " + path_ + " && " + script); }
    void open(HostFolder& folder) {
        std::string error;
        std::string real;
        ASSERT_TRUE(folder.open(path_, error, real)) << error;
    }

    const Home home_;
    std::unique_ptr<Connected> host_;
    std::string path_;
};

TEST_F(RemoteFolder, ListReadAndChange) {
    there("mkdir src && printf one > a.txt && printf two > src/b.cpp && ln -s a.txt link && head -c 5000 /dev/zero > big && : > empty");
    HostFolder folder(host_->agent);
    open(folder);
    const HostFolder::List list = folder.list();
    ASSERT_EQ(list.error, "");
    EXPECT_FALSE(list.git);
    EXPECT_NE(list.note, "");
    std::map<std::string, Listed> files;
    for (const Listed& file : list.files) {
        files[file.path] = file;
    }
    ASSERT_EQ(files.size(), 5u);
    EXPECT_EQ(files["link"].kind, Listed::Kind::Link);
    EXPECT_EQ(files["big"].size, 5000u);

    Names got;
    std::string error;
    ASSERT_TRUE(folder.read({"a.txt", "gone", "big", "empty", "link", "../../x", "src/b.cpp"}, 1000, [&](const Fetched& file, std::string& bytes) {
        got.push_back(file.error.empty() ? bytes : "!");
        if (file.at == 0) {
            EXPECT_EQ(file.stamp, files["a.txt"].stamp);
        }
    }, error)) << error;
    EXPECT_EQ(got, (Names{"one", "!", "!", "", "!", "!", "two"}));
    EXPECT_TRUE(folder.read({}, 1000, {}, error));

    HostFolder::Change change = folder.write("a.txt", Sha256::of("one"), "uno");
    ASSERT_EQ(change.is, Is::Done) << change.error;
    EXPECT_EQ(there("cat a.txt"), "uno");
    there("printf mine > a.txt");
    change = folder.write("a.txt", Sha256::of("uno"), "dos");
    EXPECT_EQ(change.is, Is::Conflict);
    EXPECT_EQ(change.sum, Sha256::of("mine"));
    EXPECT_EQ(there("cat a.txt"), "mine");
    change = folder.write("link", Sha256::of("mine"), "dos");
    EXPECT_EQ(change.is, Is::Conflict);
    EXPECT_TRUE(change.other);

    const std::string odd = "new/na me \xC5\xBC \"q\".txt";
    const std::string large(3u << 20, 'z');   // more than is ever under way
    ASSERT_EQ(folder.write(odd, "", large, true).is, Is::Done);
    EXPECT_EQ(there("find new -type f -perm -100 -size 3072k | wc -l"), "1");
    ASSERT_EQ(folder.rename(odd, "moved.txt", Sha256::of(large)).is, Is::Done);
    EXPECT_EQ(folder.removeFolder("new").is, Is::Done);
    EXPECT_EQ(folder.remove("moved.txt", Sha256::of("x")).is, Is::Conflict);
    EXPECT_EQ(folder.remove("moved.txt", Sha256::of(large)).is, Is::Done);
    EXPECT_EQ(folder.write("../x", "", "x").is, Is::Failed);
    EXPECT_EQ(folder.write(std::string(100000, '\n'), "", "x").is, Is::Failed);
    EXPECT_EQ(there("ls -A | tr '\\n' ' '"), "a.txt big empty link src ") << "nothing temporary";
    EXPECT_EQ(folder.list().files.size(), 5u) << "and it still answers";
}

TEST_F(RemoteFolder, OnlyAProjectsFolderOpensAndByItsRealName) {
    wsl("ln -s " + path_ + " " + home_.folder() + "/alias && mkdir -p " + home_.folder() + "/.ssh");
    const auto refused = [this](const std::string& path, std::string* real = nullptr) {
        HostFolder folder(host_->agent);
        std::string error;
        std::string leads;
        EXPECT_FALSE(folder.open(path, error, leads)) << path;
        if (real != nullptr) {
            *real = leads;
        }
        EXPECT_EQ(folder.write("x", "", "x").is, Is::Failed) << path;
        return error;
    };
    std::string real;
    EXPECT_NE(refused(home_.folder() + "/alias", &real), "");
    EXPECT_EQ(real, path_);
    for (const std::string& path : {home_.folder(), home_.folder() + "/.ssh", std::string("/"), std::string("/etc"), std::string("/bin"), path_ + "/none", path_ + "/../project", std::string("project"), std::string()}) {
        EXPECT_NE(refused(path), "") << path;
    }
    EXPECT_EQ(there("ls -A"), "");

    const Browsed home = browse(host_->agent, "");
    EXPECT_EQ(home.error, "");
    EXPECT_EQ(home.path, home_.folder());
    EXPECT_NE(home.refusal, "");
    EXPECT_EQ(home.folders, (Names{".codetools", ".ssh", "alias", "project"}));
    EXPECT_EQ(browse(host_->agent, home_.folder() + "/alias").path, path_);
    EXPECT_EQ(browse(host_->agent, path_).refusal, "");
    EXPECT_NE(browse(host_->agent, path_ + "/none").error, "");
}

TEST_F(RemoteFolder, StoppingWhileItReadsAndALostConnection) {
    there("for i in 1 2 3 4 5 6 7 8 9; do head -c 4000000 /dev/zero > f$i; done");
    HostFolder folder(host_->agent);
    open(folder);
    std::string error;
    std::size_t files = 0;
    EXPECT_FALSE(folder.read({"f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9"}, 5000000, [&](const Fetched&, std::string&) {
        if (++files == 2) {
            folder.cancel();
        }
    }, error));
    EXPECT_EQ(error, "stopped");
    EXPECT_EQ(folder.write("x", "", "x").error, "stopped");

    // Another goes on; and what waits ends with the connection.
    HostFolder second(host_->agent);
    open(second);
    EXPECT_EQ(second.list().files.size(), 9u);
    std::thread stopper([this]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        host_->agent.stop();
    });
    HostFolder::Change change;
    for (int i = 0; i < 100000 && (i == 0 || change.is == Is::Done); ++i) {
        change = second.write("n", i == 0 ? "" : Sha256::of(std::to_string(i - 1)), std::to_string(i));
    }
    stopper.join();
    EXPECT_EQ(change.is, Is::Failed);
    EXPECT_NE(change.error, "");
    EXPECT_EQ(there("ls -A | grep -c codetools- || true"), "0");
}

// The first copy, and what a save costs (docs/remote-host-plan.md has the numbers).
TEST_F(RemoteFolder, FiveThousandFiles) {
    there("mkdir d && cd d && head -c 41000000 /dev/urandom | split -b 8200 -a 4 -");
    HostFolder folder(host_->agent);
    open(folder);
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count()); };
    auto start = Clock::now();
    const HostFolder::List list = folder.list();
    RecordProperty("list_ms", ms(start));
    ASSERT_EQ(list.error, "");
    ASSERT_EQ(list.files.size(), 5000u);
    Names paths;
    for (const Listed& file : list.files) {
        paths.push_back(file.path);
    }
    std::string error;
    std::size_t bytes = 0;
    start = Clock::now();
    ASSERT_TRUE(folder.read(paths, 10000, [&bytes](const Fetched&, std::string& text) { bytes += text.size(); }, error)) << error;
    const int read = ms(start);
    EXPECT_EQ(bytes, 41000000u);
    std::string old;
    start = Clock::now();
    for (int i = 0; i < 100; ++i) {
        const std::string text(8000, static_cast<char>('a' + i % 26));
        ASSERT_EQ(folder.write("saved.cpp", old.empty() ? "" : Sha256::of(old), text).is, Is::Done);
        old = text;
    }
    std::printf("read %d ms, 100 saves %d ms\n", read, ms(start));
}
