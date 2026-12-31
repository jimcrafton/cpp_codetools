// remote/copy.h: the copy here of a folder on a host, through the real agent in WSL.
#include "remotehost.h"

#include <remote/copy.h>
#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include <process.h>

using namespace remote;
using namespace remotehost;
namespace fs = std::filesystem;
using Names = std::vector<std::string>;
using Deletes = HostCopy::Allowed::Deletes;

namespace {

std::string sorted(Names names) {
    std::sort(names.begin(), names.end());
    std::string text;
    for (const std::string& name : names) {
        text += (text.empty() ? "" : " ") + name;
    }
    return text;
}

std::string all(const Names& notes) {
    std::string text;
    for (const std::string& note : notes) {
        text += note + "\n";
    }
    return text;
}

} // namespace

TEST(HostCopyPlace, IsAlwaysTheSameAndSafe) {
    const fs::path root = L"C:\\hosts";
    const fs::path place = HostCopy::placeFor(root, "Dev box", "/home/me/project");
    EXPECT_EQ(place, HostCopy::placeFor(root, "Dev box", "/home/me/project"));
    EXPECT_NE(place, HostCopy::placeFor(root, "Dev box", "/home/you/project"));
    EXPECT_NE(place, HostCopy::placeFor(root, "Other", "/home/me/project"));
    for (const char* name : {"..", "con", "a:b", "x/../../..", "a\\b", "end."}) {
        for (const fs::path& at : {HostCopy::placeFor(root, name, "/home/me/p"), HostCopy::placeFor(root, "h", std::string("/home/me/") + name)}) {
            EXPECT_EQ(at.lexically_normal(), at) << name;
            EXPECT_EQ(at.parent_path().parent_path(), root) << name;
            EXPECT_EQ(at.filename().wstring().find(L':'), std::wstring::npos) << name;
        }
    }
}

class RemoteCopy : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        host_ = std::make_unique<Connected>(wslHost(), home_.folder());
        ASSERT_TRUE(host_->started()) << host_->problem;
        path_ = home_.folder() + "/project";
        wsl("mkdir " + path_);
        static std::atomic<int> count{0};
        root_ = fs::temp_directory_path() / ("codetools-copy-" + std::to_string(_getpid()) + "-" + std::to_string(count++));
        fs::create_directories(root_);
        folder_ = std::make_unique<HostFolder>(host_->agent);
        std::string error;
        std::string real;
        ASSERT_TRUE(folder_->open(path_, error, real)) << error;
    }
    void TearDown() override {
        copy_.reset();
        folder_.reset();
        std::error_code ec;
        if (!root_.empty()) {
            fs::remove_all(root_, ec);
        }
    }

    std::string there(const std::string& script) { return wsl("cd " + path_ + " && " + script); }
    void open(HostCopy::Limits limits = HostCopy::Limits()) {
        copy_.reset();
        copy_ = std::make_unique<HostCopy>(root_ / "project", "Test", path_, limits);
        std::string error;
        ASSERT_TRUE(copy_->open(error)) << error;
    }
    HostCopy::Result sync(HostCopy::Allowed allowed = {}) {
        HostCopy::Result result = copy_->sync(*folder_, allowed, cancel_, {});
        EXPECT_EQ(result.error, "");
        return result;
    }
    HostCopy::Result send(const Names& paths, HostCopy::Allowed allowed = {}) {
        HostCopy::Result result = copy_->send(*folder_, paths, allowed, cancel_);
        EXPECT_EQ(result.error, "");
        return result;
    }
    fs::path at(const std::string& path) const { return root_ / "project" / fs::u8path(path); }
    bool here(const std::string& path) const { return fs::exists(at(path)); }
    std::string read(const std::string& path) const {
        std::ifstream in(at(path), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    void write(const std::string& path, const std::string& bytes) const {
        fs::create_directories(at(path).parent_path());
        std::ofstream(at(path), std::ios::binary | std::ios::trunc) << bytes;
    }

    const Home home_;
    std::unique_ptr<Connected> host_;
    std::string path_;
    fs::path root_;
    std::unique_ptr<HostFolder> folder_;
    std::unique_ptr<HostCopy> copy_;
    std::atomic<bool> cancel_{false};
};

TEST_F(RemoteCopy, FirstCopyBringsWhatWindowsCanHave) {
    there("git init -q . && mkdir src out && printf one > src/a.cpp && printf 'out/\\n' > .gitignore && printf x > out/a.o && ln -s src/a.cpp link && "
          "head -c 3000000 /dev/zero > big && printf 1 > Same.txt && printf 2 > same.txt && printf 3 > 'a:b' && printf 4 > nul.txt && printf 5 > $(printf 'bad\\377') && : > empty");
    HostCopy::Limits limits;
    limits.fileBytes = 1u << 20;
    open(limits);
    const HostCopy::Result result = sync();
    EXPECT_EQ(sorted(result.fetched), ".gitignore Same.txt empty src/a.cpp");
    EXPECT_EQ(read("src/a.cpp"), "one");
    EXPECT_FALSE(here("out"));
    EXPECT_FALSE(here(".git"));
    EXPECT_FALSE(here("link"));
    const std::string notes = all(result.notes);
    for (const char* said : {"link", "big", "same.txt", "a:b", "nul.txt", "no UTF-8"}) {
        EXPECT_NE(notes.find(said), std::string::npos) << said << " in " << notes;
    }
    EXPECT_TRUE(result.sent.empty());
    EXPECT_TRUE(result.deleted.empty()) << "what was left out isn't deleted there";
    const HostCopy::Result again = sync();
    EXPECT_TRUE(again.fetched.empty() && again.sent.empty() && again.deleted.empty() && again.conflicts.empty());
}

TEST_F(RemoteCopy, WhatChangesOnOneSideReachesTheOther) {
    there("mkdir src && printf one > a.txt && printf '#!/bin/sh\\n' > run.sh && chmod 755 run.sh && printf two > src/b.txt && printf three > c.txt");
    open();
    sync();
    write("a.txt", "uno");
    write("run.sh", "#!/bin/sh\necho\n");
    write("new/deep/d.txt", "new");
    const HostCopy::Result sent = send({"a.txt", "run.sh", "new"});
    EXPECT_EQ(sorted(sent.sent), "a.txt new/deep/d.txt run.sh");
    EXPECT_EQ(there("cat a.txt new/deep/d.txt && stat -c %a run.sh"), "unonew755");
    EXPECT_TRUE(send({"a.txt", "run.sh", "new"}).sent.empty()) << "once is enough";

    fs::rename(at("run.sh"), at("go.sh"));
    fs::remove_all(at("new"));
    const HostCopy::Result moved = send({"run.sh", "go.sh", "new"});
    EXPECT_EQ(sorted(moved.sent), "go.sh");
    EXPECT_EQ(there("stat -c %a go.sh; ls | tr '\\n' ' '"), "755\na.txt c.txt go.sh src ") << "renamed with its mode, and the empty folder is gone";

    there("printf dos > a.txt && rm src/b.txt && printf late > late.txt");
    const HostCopy::Result came = sync();
    EXPECT_EQ(sorted(came.fetched), "a.txt late.txt");
    EXPECT_EQ(sorted(came.removed), "src/b.txt");
    EXPECT_EQ(read("a.txt"), "dos");
    EXPECT_FALSE(here("src"));
    EXPECT_TRUE(came.sent.empty() && came.deleted.empty());
}

TEST_F(RemoteCopy, AFileChangedOnBothSidesWaitsForTheUser) {
    there("printf 'base\\n' > a.txt && printf 'base\\n' > b.txt && printf 'base\\n' > gone.txt && printf 'base\\n' > back.txt");
    open();
    sync();
    there("printf 'host\\n' > a.txt && printf 'host\\n' > b.txt && rm gone.txt && printf 'host\\n' > back.txt");
    for (const char* path : {"a.txt", "b.txt", "gone.txt"}) {
        write(path, "mine\n");
    }
    fs::remove(at("back.txt"));
    const HostCopy::Result result = send({"a.txt", "b.txt", "gone.txt", "back.txt"});
    EXPECT_EQ(sorted(result.conflicts), "a.txt b.txt gone.txt");
    EXPECT_TRUE(result.sent.empty() && result.deleted.empty());
    EXPECT_EQ(there("cat a.txt b.txt back.txt; ls | wc -l"), "host\nhost\nhost\n3") << "nothing was written there";
    EXPECT_EQ(read("a.txt"), "mine\n");
    EXPECT_EQ(read("back.txt"), "host\n") << "deleted here, changed there: it comes back";

    const auto a = copy_->conflict("a.txt");
    ASSERT_TRUE(a);
    EXPECT_EQ(a->theirs, "host\n");
    EXPECT_EQ(a->base, "base\n");
    EXPECT_TRUE(copy_->conflict("gone.txt")->gone);
    write("a.txt", "mine again\n");
    EXPECT_TRUE(send({"a.txt"}).sent.empty()) << "until the user has said";
    EXPECT_FALSE(copy_->keepMine("a.txt", Sha256::of("another")));

    write("a.txt", "merged\n");
    ASSERT_TRUE(copy_->keepMine("a.txt", a->sum));
    ASSERT_TRUE(copy_->keepMine("gone.txt", ""));
    std::string error;
    ASSERT_TRUE(copy_->takeTheirs("b.txt", error)) << error;
    EXPECT_EQ(sorted(send({"a.txt", "b.txt", "gone.txt"}).sent), "a.txt gone.txt");
    EXPECT_EQ(there("cat a.txt b.txt gone.txt"), "merged\nhost\nmine");
    EXPECT_EQ(read("b.txt"), "host\n");
    EXPECT_TRUE(copy_->conflicts().empty());

    there("printf 'host 2\\n' > a.txt");
    write("a.txt", "mine 2\n");
    EXPECT_EQ(sorted(sync().conflicts), "a.txt");
    there("printf 'host 3\\n' > a.txt");
    ASSERT_TRUE(copy_->keepMine("a.txt", Sha256::of("host 2\n")));
    EXPECT_EQ(sorted(send({"a.txt"}).conflicts), "a.txt") << "it changed there again since the user looked";
    EXPECT_EQ(there("cat a.txt"), "host 3");
    write("a.txt", "host 3\n");
    EXPECT_TRUE(sync().conflicts.empty()) << "the same on both sides is none";
}

TEST_F(RemoteCopy, ManyDeletionsAreAsked) {
    there("for i in $(seq 1 25); do printf $i > f$i; done");
    open();
    sync();
    for (int i = 1; i <= 25; ++i) {
        fs::remove(at("f" + std::to_string(i)));
    }
    write("keep", "k");
    const HostCopy::Result asked = sync();
    EXPECT_EQ(asked.askDeletes.size(), 25u);
    EXPECT_TRUE(asked.deleted.empty());
    EXPECT_EQ(there("ls | wc -l"), "26");
    HostCopy::Allowed allowed;
    allowed.deletes = Deletes::Restore;
    EXPECT_EQ(sync(allowed).fetched.size(), 25u);
    EXPECT_EQ(read("f25"), "25");
    for (int i = 1; i <= 25; ++i) {
        fs::remove(at("f" + std::to_string(i)));
    }
    allowed.deletes = Deletes::Yes;
    EXPECT_EQ(sync(allowed).deleted.size(), 25u);
    EXPECT_EQ(there("ls"), "keep");
}

TEST_F(RemoteCopy, ADeletedCopyDeletesNothingThere) {
    there("printf one > a.txt && printf two > b.txt");
    open();
    sync();
    copy_.reset();
    fs::remove_all(root_ / "project");
    open();
    const HostCopy::Result result = sync();
    EXPECT_EQ(sorted(result.fetched), "a.txt b.txt");
    EXPECT_TRUE(result.deleted.empty() && result.askDeletes.empty());
    EXPECT_EQ(there("cat a.txt b.txt"), "onetwo");
}

TEST_F(RemoteCopy, WhatGitIgnoresOrWasBuiltHereIsNotSent) {
    there("git init -q . && printf '*.log\\n' > .gitignore");
    open();
    sync();
    write("x.log", "x");
    write("a.txt", "a");
    write("build/CMakeCache.txt", "x");
    write("build/sub/y.txt", "x");
    write(".codetools/state.json5", "x");
    write(".git/config", "x");
    const HostCopy::Result result = sync();
    EXPECT_EQ(sorted(result.sent), "a.txt");
    EXPECT_NE(all(result.notes).find("x.log"), std::string::npos);
    EXPECT_EQ(there("ls -A | tr '\\n' ' '"), ".git .gitignore a.txt ");
}

TEST_F(RemoteCopy, WhatIsIgnoredLaterStaysOnBothSides) {
    there("git init -q . && printf one > a.log");
    open();
    sync();
    there("printf '*.log\\n' > .gitignore");
    const HostCopy::Result result = sync();
    EXPECT_TRUE(result.removed.empty() && result.deleted.empty());
    EXPECT_EQ(read("a.log"), "one");
    write("a.log", "two");
    EXPECT_EQ(sorted(send({"a.log"}).sent), "a.log");
}

TEST_F(RemoteCopy, RecordsAreKeptAndBelongToOneWindow) {
    there("printf one > a.txt");
    open();
    sync();
    {
        HostCopy second(root_ / "project", "Test", path_);
        std::string error;
        EXPECT_FALSE(second.open(error));
        EXPECT_NE(error.find("another window"), std::string::npos) << error;
    }
    copy_.reset();
    write("a.txt", "changed while closed");
    {
        // The last entry was cut off by a crash.
        std::ofstream(root_ / "project.host" / "files", std::ios::binary | std::ios::app) << "= - 12";
    }
    open();
    EXPECT_EQ(sorted(sync().sent), "a.txt");
    EXPECT_EQ(there("cat a.txt"), "changed while closed");
    open();
    there("printf two > a.txt");
    write("a.txt", "mine");
    sync();
    ASSERT_TRUE(copy_->conflict("a.txt"));
    EXPECT_EQ(copy_->conflict("a.txt")->base, "changed while closed");
    copy_.reset();
    HostCopy other(root_ / "project", "Test", path_ + "2");
    std::string error;
    EXPECT_FALSE(other.open(error)) << "another folder's";
}

TEST_F(RemoteCopy, LargeFoldersAreAskedAboutFirst) {
    there("printf one > a.txt && printf two > b.txt && printf three > c.txt");
    HostCopy::Limits limits;
    limits.files = 2;
    open(limits);
    const HostCopy::Result asked = sync();
    EXPECT_EQ(asked.askFiles, 3u);
    EXPECT_EQ(asked.askBytes, 11u);
    EXPECT_FALSE(here("a.txt"));
    HostCopy::Allowed allowed;
    allowed.large = true;
    EXPECT_EQ(sync(allowed).fetched.size(), 3u);
}

TEST_F(RemoteCopy, NothingGoesThroughALinkHere) {
    there("mkdir src && printf one > src/a.txt");
    open();
    sync();
    const fs::path outside = root_ / "outside";
    fs::create_directories(outside);
    std::ofstream(outside / "a.txt") << "secret";
    std::ofstream(outside / "b.txt") << "secret";
    fs::remove_all(at("src"));
    // A junction needs no rights.
    ASSERT_EQ(std::system(("cmd /c mklink /J \"" + at("src").string() + "\" \"" + outside.string() + "\" >nul").c_str()), 0);
    there("printf two > src/a.txt && printf new > src/c.txt");
    const HostCopy::Result result = sync();
    EXPECT_TRUE(result.sent.empty()) << sorted(result.sent);
    EXPECT_EQ(std::distance(fs::directory_iterator(outside), fs::directory_iterator()), 2) << "nothing was written there";
    EXPECT_NE(all(result.notes).find("link"), std::string::npos);
    EXPECT_EQ(there("cat src/a.txt; ls src | tr '\\n' ' '"), "twoa.txt c.txt ");
    fs::remove(at("src"));
}

TEST_F(RemoteCopy, WhatWaitsIsKnownWithoutTheHost) {
    there("mkdir src && printf one > a.txt && printf two > src/b.txt && printf three > c.txt");
    open();
    sync();
    EXPECT_TRUE(copy_->changed().empty());
    write("a.txt", "one more");
    write("src/new.txt", "x");
    write("build/CMakeCache.txt", "x");
    write("build/x.o", "x");
    write("c.txt", "three");   // written, but the same
    fs::remove(at("src/b.txt"));
    EXPECT_EQ(sorted(copy_->changed()), "a.txt src/b.txt src/new.txt");
    EXPECT_EQ(sorted(copy_->changed({"src", "build", "../x"})), "src/b.txt src/new.txt");
}

TEST_F(RemoteCopy, AFolderThatIsGoneOrEmptiedDeletesNothing) {
    there("printf one > a.txt && printf two > b.txt");
    open();
    sync();
    fs::remove(at("a.txt"));
    fs::remove(at("b.txt"));
    EXPECT_EQ(send({"a.txt", "b.txt"}).askDeletes.size(), 2u) << "all there is";
    fs::remove_all(root_ / "project");
    const HostCopy::Result gone = copy_->send(*folder_, {"a.txt", "b.txt"}, {}, cancel_);
    EXPECT_NE(gone.error, "");
    EXPECT_EQ(there("cat a.txt b.txt"), "onetwo");
}

TEST_F(RemoteCopy, StoppedAndGoingOn) {
    there("for i in $(seq 1 300); do printf $i > f$i; done");
    open();
    const HostCopy::Result stopped = copy_->sync(*folder_, {}, cancel_, [this](std::size_t done, std::size_t) { cancel_ = cancel_ || done == 100; });
    EXPECT_NE(stopped.error, "");
    EXPECT_GE(stopped.fetched.size(), 100u);
    EXPECT_LT(stopped.fetched.size(), 300u);
    EXPECT_TRUE(stopped.deleted.empty());
    cancel_ = false;
    folder_ = std::make_unique<HostFolder>(host_->agent);
    std::string error;
    std::string real;
    ASSERT_TRUE(folder_->open(path_, error, real)) << error;
    open();
    EXPECT_EQ(sync().fetched.size(), 300u - stopped.fetched.size());
    EXPECT_EQ(there("ls | wc -l"), "300");
}

// Not a limit: what it takes is printed.
TEST_F(RemoteCopy, FiveThousandFiles) {
    there("for d in $(seq 1 50); do mkdir d$d; for i in $(seq 1 100); do head -c 8000 /dev/urandom | base64 > d$d/f$i.txt; done; done");
    open();
    using Clock = std::chrono::steady_clock;
    const auto took = [](Clock::time_point since) { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count()) + " ms"; };
    Clock::time_point start = Clock::now();
    EXPECT_EQ(sync().fetched.size(), 5000u);
    std::cout << "first copy " << took(start);
    start = Clock::now();
    EXPECT_TRUE(sync().fetched.empty());
    std::cout << ", nothing changed " << took(start);
    start = Clock::now();
    EXPECT_TRUE(copy_->changed().empty());
    std::cout << ", without the host " << took(start);
    start = Clock::now();
    open();
    std::cout << ", records read " << took(start);
    write("d1/f1.txt", "x");
    start = Clock::now();
    EXPECT_EQ(send({"d1/f1.txt"}).sent.size(), 1u);
    std::cout << ", one save " << took(start) << "\n";
}
