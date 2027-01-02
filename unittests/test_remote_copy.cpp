// remote/copy.h: the copy here of a folder on a host, through the real agent in WSL.
#include "remotehost.h"
#include "tempfolder.h"

#include "../src/remote/hostfiles.h"

#include <remote/copy.h>
#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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

TEST(HostFiles, DevicesAreNoFileNames) {
    for (const char* bad : {"con", "NUL", "nul.txt", "Aux.tar.gz", "prn", "com0", "COM9.log", "lpt3", "com\xC2\xB9", "COM\xC2\xB2.txt", "com\xC2\xB3.", "LPT\xC2\xB9.a.b", "lpt\xC2\xB2",
                            "lpt\xC2\xB3", "CONIN$", "conin$", "CONOUT$", "ConOut$.txt", "nul .txt", "a:b", "a\\b", "a ", "a.", "", "a\tb"}) {
        EXPECT_FALSE(windowsName(bad)) << bad;
    }
    for (const char* good : {"console", "conin", "conout", "conin$x", "$conin$", "com", "com10", "com1a", "com\xC2\xB9\xC2\xB9", "com\xC2\xB9x", "com\xE2\x81\xB4", "xcom\xC2\xB9", "lpt\xC2", "x\xC2\xB2.txt",
                             ".nul", "nul_.txt", " com1", "a b", "\xC3\x89.txt"}) {
        EXPECT_TRUE(windowsName(good)) << good;
    }
}

// Windows itself has the last word on every character there is one unit for.
TEST(HostFiles, NamesAreFoldedAsWindowsDoes) {
    using Upcase = WCHAR(NTAPI*)(WCHAR);
    const auto upcase = reinterpret_cast<Upcase>(reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "RtlUpcaseUnicodeChar")));
    ASSERT_NE(upcase, nullptr);
    std::string wrong;
    std::size_t folded = 0;
    for (unsigned unit = 1; unit < 0x10000; ++unit) {
        if (unit >= 0xD800 && unit < 0xE000) {
            continue;
        }
        const std::wstring one(1, static_cast<wchar_t>(unit));
        const std::wstring upper(1, upcase(one[0]));
        folded += upper != one ? 1 : 0;
        if (foldedName(fs::path(one).u8string()) != fs::path(upper).u8string()) {
            wrong += std::to_string(unit) + " ";
        }
    }
    EXPECT_EQ(wrong, "");
    EXPECT_GT(folded, 900u);
    EXPECT_EQ(foldedName("src/\xC3\xA9t\xC3\xA9.TXT"), foldedName("SRC/\xC3\x89T\xC3\x89.txt"));
    EXPECT_EQ(foldedName(""), "");
}

// And the disk: two names are one file there exactly when they fold to the same.
TEST(HostFiles, NamesThatFoldAlikeAreOneFileOnTheDisk) {
    TempFolder folder("fold");
    const std::vector<std::pair<std::string, std::string>> pairs{
        {"a", "A"}, {"\xC3\xA9", "\xC3\x89"}, {"\xCF\x83", "\xCE\xA3"}, {"\xCF\x82", "\xCE\xA3"}, {"\xD0\xB6", "\xD0\x96"}, {"\xC3\x9F", "ss"}, {"\xC3\x9F", "\xE1\xBA\x9E"}, {"\xC4\xB1", "I"},
        {"i", "\xC4\xB0"}, {"\xE2\x84\xAA", "k"}, {"\xC3\xBF", "\xC5\xB8"}, {"e\xCC\x81", "\xC3\xA9"}, {"\xF0\x90\x90\xA8", "\xF0\x90\x90\x80"}};
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const fs::path place = folder.path() / std::to_string(i);
        fs::create_directories(place);
        std::ofstream(place / fs::u8path(pairs[i].first)) << "x";
        EXPECT_EQ(fs::exists(place / fs::u8path(pairs[i].second)), foldedName(pairs[i].first) == foldedName(pairs[i].second)) << i;
    }
}

TEST_F(RemoteCopy, FirstCopyBringsWhatWindowsCanHave) {
    there("git init -q . && mkdir src out && printf one > src/a.cpp && printf 'out/\\n' > .gitignore && printf x > out/a.o && ln -s src/a.cpp link && "
          "head -c 3000000 /dev/zero > big && printf 1 > Same.txt && printf 2 > same.txt && printf 3 > 'a:b' && printf 4 > nul.txt && printf 5 > $(printf 'bad\\377') && : > empty && "
          "printf 6 > $(printf 'caf\\303\\211') && printf 7 > $(printf 'caf\\303\\251') && printf 8 > $(printf 'com\\302\\271.txt') && printf 9 > 'CONIN$'");
    HostCopy::Limits limits;
    limits.fileBytes = 1u << 20;
    open(limits);
    const HostCopy::Result result = sync();
    EXPECT_EQ(sorted(result.fetched), ".gitignore Same.txt caf\xC3\x89 empty src/a.cpp");
    EXPECT_EQ(read("caf\xC3\xA9"), "6") << "the first of the two";
    EXPECT_EQ(read("src/a.cpp"), "one");
    EXPECT_FALSE(here("out"));
    EXPECT_FALSE(here(".git"));
    EXPECT_FALSE(here("link"));
    const std::string notes = all(result.notes);
    for (const char* said : {"link", "big", "same.txt", "a:b", "nul.txt", "no UTF-8", "caf\xC3\xA9 / caf\xC3\x89", "com\xC2\xB9.txt", "CONIN$"}) {
        EXPECT_NE(notes.find(said), std::string::npos) << said << " in " << notes;
    }
    EXPECT_TRUE(result.sent.empty());
    EXPECT_TRUE(result.deleted.empty()) << "what was left out isn't deleted there";
    const HostCopy::Result again = sync();
    EXPECT_TRUE(again.fetched.empty() && again.sent.empty() && again.deleted.empty() && again.conflicts.empty());
}

// One folder here would mix them, and send the mix back.
TEST_F(RemoteCopy, FoldersThatDifferOnlyInCapitalsAreNotMixed) {
    there("mkdir -p Src src/deep $(printf '\\303\\211t') $(printf '\\303\\251t') && printf 1 > Src/a.txt && printf 2 > src/b.txt && printf 3 > src/deep/c.txt && "
          "printf 4 > $(printf '\\303\\211t/a') && printf 5 > $(printf '\\303\\251t/b')");
    open();
    const std::string before = there("find . -type f | sort");
    HostCopy::Result result = sync();
    EXPECT_EQ(sorted(result.fetched), "Src/a.txt \xC3\x89t/a");
    EXPECT_NE(all(result.notes).find("the first stays on the host: src/b.txt / Src"), std::string::npos) << all(result.notes);
    for (int i = 0; i < 2; ++i) {
        result = sync();
        EXPECT_EQ(sorted(result.sent) + sorted(result.deleted) + sorted(result.fetched), "");
    }
    EXPECT_EQ(there("find . -type f | sort"), before);
    EXPECT_FALSE(here("Src/b.txt"));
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

// Windows gives writes within some 15 ms the same time: the size and the time alone would miss these.
TEST_F(RemoteCopy, ChangesOfTheSameSizeRightAfterEachOtherAllArrive) {
    there("printf 00 > a.txt && printf 00 > b.txt");
    open();
    sync();
    for (int i = 10; i < 40; ++i) {
        write("a.txt", std::to_string(i));
        EXPECT_EQ(sorted(send({"a.txt"}).sent), "a.txt") << i;
    }
    EXPECT_EQ(there("cat a.txt"), "39");
    // The same time to the tick, as a quick program would leave it.
    const fs::file_time_type time = fs::last_write_time(at("a.txt"));
    write("a.txt", "xy");
    fs::last_write_time(at("a.txt"), time);
    EXPECT_EQ(sorted(send({"a.txt"}).sent), "a.txt");
    EXPECT_TRUE(send({"a.txt"}).sent.empty()) << "once is enough";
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

// ---- what changes on the host (RH-6c) ----

class RemoteWatch : public RemoteCopy {
protected:
    void TearDown() override {
        watch_.reset();
        RemoteCopy::TearDown();
    }
    void watch() {
        HostWatch::Events events;
        events.changed = [this](std::vector<Listed> files) {
            std::lock_guard<std::mutex> lock(mutex_);
            for (const Listed& file : files) {
                told_[file.path] = file;
            }
            ++batches_;
            changed_.notify_all();
        };
        events.polling = [this](const std::string& reason) {
            std::lock_guard<std::mutex> lock(mutex_);
            polling_ = reason;
        };
        events.ended = [this](const std::string& error) {
            std::lock_guard<std::mutex> lock(mutex_);
            ended_ = error.empty() ? "ended" : error;
            changed_.notify_all();
        };
        watch_ = std::make_unique<HostWatch>(host_->agent);
        std::string error;
        ASSERT_TRUE(watch_->start(path_, events, error)) << error;
        EXPECT_EQ(polling_, "");
    }
    // The next changes, once all these files are among them.
    std::vector<Listed> told(const Names& wanted) {
        std::unique_lock<std::mutex> lock(mutex_);
        EXPECT_TRUE(changed_.wait_for(lock, std::chrono::seconds(10), [&]() {
            return std::all_of(wanted.begin(), wanted.end(), [this](const std::string& path) { return told_.count(path) != 0; });
        }));
        std::vector<Listed> files;
        for (const auto& [path, file] : told_) {
            files.push_back(file);
        }
        told_.clear();
        return files;
    }
    HostCopy::Result receive(const std::vector<Listed>& files, HostCopy::Allowed allowed = {}) {
        HostCopy::Result result = copy_->receive(*folder_, files, allowed, cancel_);
        EXPECT_EQ(result.error, "");
        return result;
    }

    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, Listed> told_;
    std::size_t batches_ = 0;
    std::string polling_;
    std::string ended_;
    std::unique_ptr<HostWatch> watch_;
};

TEST_F(RemoteWatch, ACheckoutThereComesHere) {
    there("git init -q -b main . && printf one > a.txt && mkdir src old && printf b > src/b.txt && printf o > old/o.txt && printf '*.log' > .gitignore && git add -A && "
          "git -c user.name=t -c user.email=t@t commit -qm one && git switch -qc other && git rm -rq old && printf two > a.txt && mkdir new && printf n > new/n.txt && git add -A && "
          "git -c user.name=t -c user.email=t@t commit -qm two && git switch -q main");
    open();
    watch();
    ASSERT_FALSE(HasFatalFailure());
    sync();
    there("git switch -q other && printf l > made.log");
    HostCopy::Result result = receive(told({"a.txt", "new/n.txt", "old/o.txt"}));
    EXPECT_EQ(sorted(result.fetched), "a.txt new/n.txt");
    EXPECT_EQ(sorted(result.removed), "old/o.txt");
    EXPECT_EQ(sorted(result.sent), "");
    EXPECT_EQ(read("a.txt"), "two");
    EXPECT_FALSE(here("old"));
    EXPECT_FALSE(here("made.log"));

    // What was sent from here comes back as news, and is none.
    write("src/b.txt", "from here");
    EXPECT_EQ(sorted(send({"src/b.txt"}).sent), "src/b.txt");
    result = receive(told({"src/b.txt"}));
    EXPECT_EQ(sorted(result.fetched) + sorted(result.sent) + sorted(result.conflicts), "");
    EXPECT_EQ(read("src/b.txt"), "from here");
}

TEST_F(RemoteWatch, WhatIsChangedHereTooIsNotReplaced) {
    there("printf one > a.txt && printf one > b.txt && printf one > c.txt && printf one > d.txt");
    open();
    watch();
    ASSERT_FALSE(HasFatalFailure());
    sync();
    write("a.txt", "mine");
    copy_->setBusy({"B.txt", "c.txt"});   // unsaved in an editor
    there("printf theirs > a.txt && printf theirs > b.txt && rm c.txt && printf theirs > d.txt");
    const std::vector<Listed> news = told({"a.txt", "b.txt", "c.txt", "d.txt"});
    HostCopy::Result result = receive(news);
    EXPECT_EQ(sorted(result.conflicts), "a.txt");
    EXPECT_EQ(sorted(result.fetched), "d.txt");
    EXPECT_EQ(sorted(result.removed), "");
    ASSERT_EQ(result.postponed.size(), 2u);
    EXPECT_EQ(read("a.txt") + read("b.txt") + read("c.txt"), "mineoneone");
    EXPECT_EQ(sorted(receive(news).conflicts), "") << "known already";

    // b is saved: both changed it. c is closed without: it goes.
    const std::vector<Listed> postponed = result.postponed;
    copy_->setBusy({});
    write("b.txt", "mine");
    result = receive(postponed);
    EXPECT_EQ(sorted(result.conflicts), "b.txt");
    EXPECT_EQ(sorted(result.removed), "c.txt");
    EXPECT_EQ(there("cat a.txt b.txt"), "theirstheirs");

    // The host takes its change back: nothing is left to ask about, and mine goes.
    there("printf one > a.txt");
    result = receive(told({"a.txt"}));
    EXPECT_EQ(sorted(result.sent), "a.txt");
    EXPECT_EQ(sorted(copy_->conflicts()), "b.txt");
    EXPECT_EQ(there("cat a.txt"), "mine");

    // The whole comparison leaves a busy file alone too.
    copy_->setBusy({"d.txt"});
    there("printf again > d.txt");
    result = sync();
    ASSERT_EQ(result.postponed.size(), 1u);
    EXPECT_EQ(result.postponed.front().path, "d.txt");
    EXPECT_EQ(read("d.txt"), "theirs");
}

TEST_F(RemoteWatch, NamesWindowsCanNotTellApartAndLimits) {
    there("printf one > a.txt && printf one > b.txt");
    HostCopy::Limits limits;
    limits.files = 4;
    open(limits);
    watch();
    ASSERT_FALSE(HasFatalFailure());
    sync();
    there("printf two > A.txt && ln -s a.txt link && mv b.txt B.txt");
    HostCopy::Result result = receive(told({"A.txt", "link", "b.txt", "B.txt"}));
    EXPECT_EQ(sorted(result.fetched), "B.txt") << "only its capitals changed";
    EXPECT_NE(all(result.notes).find("Windows can't tell two names apart, so the first stays on the host: A.txt / a.txt"), std::string::npos) << all(result.notes);
    EXPECT_NE(all(result.notes).find("Links stay on the host: link"), std::string::npos) << all(result.notes);
    EXPECT_EQ(read("a.txt"), "one");

    there("mkdir d && printf 1 > d/a");
    ASSERT_EQ(sorted(receive(told({"d/a"})).fetched), "d/a");
    there("mkdir D && printf 1 > D/b");
    result = receive(told({"D/b"}));
    EXPECT_TRUE(result.fetched.empty()) << "a folder with other capitals";
    EXPECT_NE(all(result.notes).find("D/b / d"), std::string::npos) << all(result.notes);
    there("rm -r d D");
    receive(told({"d/a"}));

    there("printf 1 > c1 && printf 1 > c2 && printf 1 > c3");
    const std::vector<Listed> many = told({"c1", "c2", "c3"});
    EXPECT_EQ(receive(many).askFiles, 5u);
    EXPECT_FALSE(here("c1"));
    HostCopy::Allowed allowed;
    allowed.large = true;
    EXPECT_EQ(sorted(receive(many, allowed).fetched), "c1 c2 c3");
}

TEST_F(RemoteWatch, EndsWithTheConnectionAndSaysSo) {
    there("printf one > a.txt");
    HostWatch wrong(host_->agent);
    std::string error;
    EXPECT_FALSE(wrong.start("/etc", {}, error));
    EXPECT_NE(error.find("it belongs to the system"), std::string::npos) << error;
    watch();
    ASSERT_FALSE(HasFatalFailure());
    host_->agent.stop();
    {
        std::unique_lock<std::mutex> lock(mutex_);
        EXPECT_TRUE(changed_.wait_for(lock, std::chrono::seconds(10), [this]() { return !ended_.empty(); }));
    }
    HostWatch late(host_->agent);
    EXPECT_FALSE(late.start(path_, {}, error));
}

TEST_F(RemoteWatch, FiveThousandFiles) {
    there("mkdir -p s && cd s && for d in $(seq 50); do mkdir d$d; for f in $(seq 100); do echo $d $f > d$d/f$f.cpp; done; done; cd .. && git init -q . && git add -A && "
          "git -c user.name=t -c user.email=t@t commit -qm one");
    open();
    const auto began = std::chrono::steady_clock::now();
    watch();
    ASSERT_FALSE(HasFatalFailure());
    const auto watched = std::chrono::steady_clock::now();
    sync();
    const auto ms = [](auto time) { return std::chrono::duration_cast<std::chrono::milliseconds>(time).count(); };
    std::cout << "watching after " << ms(watched - began) << " ms\n";
    there("for d in $(seq 50); do echo new > s/d$d/f1.cpp; done");
    Names wanted;
    for (int i = 1; i <= 50; ++i) {
        wanted.push_back("s/d" + std::to_string(i) + "/f1.cpp");
    }
    const auto changed = std::chrono::steady_clock::now();
    const std::vector<Listed> news = told(wanted);
    const auto heard = std::chrono::steady_clock::now();
    EXPECT_EQ(receive(news).fetched.size(), 50u);
    std::cout << "50 of 5,000 files: told after " << ms(heard - changed) << " ms, fetched in " << ms(std::chrono::steady_clock::now() - heard) << " ms\n";
}
