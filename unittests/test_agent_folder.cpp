// agent::ProjectFolder: what the agent does in the user's own folder, and that nothing changes when it can't. On that side, as test_agent_posix.cpp.
#include <files.h>
#include <remote/sha256.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#include <sys/mount.h>
#include <sys/xattr.h>
#endif

using namespace agent;
namespace fs = std::filesystem;
using Is = Change::Is;

namespace {

std::string sum(const std::string& text) {
    return remote::Sha256::of(text);
}

class AgentFolder : public testing::Test {
protected:
    void SetUp() override {
        std::string name = (fs::canonical(fs::temp_directory_path()) / "codetools-folder-XXXXXX").string();
        ASSERT_NE(::mkdtemp(name.data()), nullptr);
        base_ = name;
        root_ = base_ / "project";
        fs::create_directories(root_);
    }
    void TearDown() override {
        std::error_code ec;
        fs::remove_all(base_, ec);
    }
    void put(const std::string& name, const std::string& text) const {
        fs::create_directories((root_ / name).parent_path());
        std::ofstream(root_ / name, std::ios::binary) << text;
    }
    static std::string text(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
    std::string get(const std::string& name) const { return text(root_ / name); }
    // Every name below the base with its content or target: whether anything changed at all.
    std::map<std::string, std::string> all() const {
        std::map<std::string, std::string> found;
        for (const auto& entry : fs::recursive_directory_iterator(base_)) {
            found[entry.path().string()] = entry.is_symlink() ? "-> " + fs::read_symlink(entry.path()).string() : entry.is_regular_file() ? text(entry.path()) : "/";
        }
        return found;
    }
    ProjectFolder folder() const { return ProjectFolder(root_.string()); }
    std::vector<std::string> list(ProjectFolder::ListResult* result = nullptr) const {
        std::vector<std::string> names;
        const ProjectFolder::ListResult got = folder().list(build::currentEnvironment(), kNever, [&names](const remote::Listed& file) {
            names.push_back(std::string(1, static_cast<char>(file.kind)) + " " + file.path);
        });
        EXPECT_EQ(got.error, "");
        if (result != nullptr) {
            *result = got;
        }
        std::sort(names.begin(), names.end());
        return names;
    }

    const std::atomic<bool> kNever{false};
    fs::path base_;
    fs::path root_;
};

using Names = std::vector<std::string>;

} // namespace

TEST_F(AgentFolder, AFileIsReplacedOnlyWhenItIsTheOneThatWasRead) {
    put("a.txt", "one");
    ::chmod((root_ / "a.txt").c_str(), 0750);
    Change change = folder().write("a.txt", sum("one"), "two", false);
    ASSERT_EQ(change.is, Is::Done) << change.error;
    EXPECT_EQ(change.sum, sum("two"));
    EXPECT_EQ(get("a.txt"), "two");
    struct stat info {};
    ASSERT_EQ(::stat((root_ / "a.txt").c_str(), &info), 0);
    EXPECT_EQ(info.st_mode & 0777, 0750u);

    remote::Fetched header;
    std::string bytes;
    folder().read("a.txt", 100, header, bytes);
    EXPECT_EQ(header.error, "");
    EXPECT_EQ(bytes, "two");
    EXPECT_TRUE(header.executable);
    EXPECT_EQ(header.stamp, change.stamp) << "what write() says is what a list or a read says later";

    const auto before = all();
    change = folder().write("a.txt", sum("one"), "three", false);
    EXPECT_EQ(change.is, Is::Conflict);
    EXPECT_EQ(change.sum, sum("two"));
    EXPECT_FALSE(change.other);
    EXPECT_EQ(folder().write("a.txt", "", "three", false).is, Is::Conflict) << "a new file, but there is one";
    EXPECT_EQ(folder().write("gone.txt", sum("one"), "three", false).is, Is::Conflict);
    EXPECT_EQ(folder().write("sub/gone.txt", sum("one"), "three", false).is, Is::Conflict);
    EXPECT_EQ(folder().remove("a.txt", sum("one")).is, Is::Conflict);
    EXPECT_EQ(folder().rename("a.txt", "b.txt", sum("one")).is, Is::Conflict);
    EXPECT_EQ(all(), before);

    // The same change on both sides, or asked twice as the first answer was lost.
    EXPECT_EQ(folder().write("a.txt", sum("one"), "two", false).is, Is::Done);
    EXPECT_EQ(all(), before);
}

TEST_F(AgentFolder, NewFilesDeletesAndRenames) {
    ASSERT_EQ(folder().write("x/y/new.sh", "", "#!/bin/sh\n", true).is, Is::Done);
    EXPECT_EQ(get("x/y/new.sh"), "#!/bin/sh\n");
    EXPECT_EQ(::access((root_ / "x/y/new.sh").c_str(), X_OK), 0);
    ASSERT_EQ(folder().write("empty", "", "", false).is, Is::Done);
    EXPECT_NE(::access((root_ / "empty").c_str(), X_OK), 0);

    put("taken", "mine");
    EXPECT_EQ(folder().rename("empty", "taken", sum("")).is, Is::Conflict);
    EXPECT_EQ(get("taken"), "mine");
    const Change moved = folder().rename("empty", "p/q", sum(""));
    ASSERT_EQ(moved.is, Is::Done) << moved.error;
    EXPECT_FALSE(moved.stamp.empty());
    EXPECT_FALSE(fs::exists(root_ / "empty"));
    EXPECT_EQ(folder().rename("empty", "p/q", sum("")).is, Is::Done) << "asked twice";

    EXPECT_EQ(folder().remove("p/q", sum("")).is, Is::Done);
    EXPECT_EQ(folder().remove("p/q", sum("")).is, Is::Done);
    EXPECT_TRUE(fs::exists(root_ / "p")) << "the user's folders stay";
    EXPECT_EQ(folder().removeFolder("p").is, Is::Done);
    EXPECT_FALSE(fs::exists(root_ / "p"));
    EXPECT_EQ(folder().removeFolder("x").is, Is::Conflict);
    EXPECT_EQ(folder().removeFolder("taken").is, Is::Conflict);
    EXPECT_EQ(folder().removeFolder("no/such").is, Is::Done);
    EXPECT_EQ(all().size(), 5u) << "project, x, y, new.sh, taken: nothing temporary";
}

// "a link out of the folder [changes] nothing"
TEST_F(AgentFolder, NothingGoesThroughALink) {
    fs::create_directories(base_ / "outside");
    std::ofstream(base_ / "outside" / "a.txt") << "keep";
    fs::create_directory_symlink(base_ / "outside", root_ / "dir");
    fs::create_symlink(base_ / "outside" / "a.txt", root_ / "a.txt");
    fs::create_symlink("nowhere", root_ / "dead");
    put("file", "f");
    const auto before = all();
    for (const char* path : {"a.txt", "dir/a.txt", "dir/new.txt", "dead", "file/new.txt"}) {
        for (const std::string& old : {std::string(), sum("keep")}) {
            const Change change = folder().write(path, old, "new", false);
            EXPECT_EQ(change.is, Is::Conflict) << path;
            EXPECT_TRUE(change.other) << path;
        }
        EXPECT_EQ(folder().remove(path, sum("keep")).is, Is::Conflict) << path;
        EXPECT_EQ(folder().rename(path, "b.txt", sum("keep")).is, Is::Conflict) << path;
        EXPECT_EQ(folder().rename("file", path, sum("f")).is, Is::Conflict) << path;
        remote::Fetched header;
        std::string bytes;
        folder().read(path, 100, header, bytes);
        EXPECT_NE(header.error, "") << path;
        EXPECT_EQ(bytes, "");
    }
    EXPECT_EQ(folder().removeFolder("dir").is, Is::Conflict);
    for (const char* path : {"../outside/a.txt", "/etc/passwd", "", ".", "x//y", ".git/config", "sub/.GIT/hooks/x", ".codetools/x"}) {
        EXPECT_EQ(folder().write(path, "", "new", false).is, Is::Failed) << path;
        EXPECT_EQ(folder().write(path, sum("keep"), "new", false).is, Is::Failed) << path;
        EXPECT_EQ(folder().remove(path, sum("keep")).is, Is::Failed) << path;
        EXPECT_EQ(folder().rename("file", path, sum("f")).is, Is::Failed) << path;
    }
    EXPECT_EQ(all(), before);

    // The folder itself, reached through one.
    fs::create_directory_symlink(root_, base_ / "alias");
    EXPECT_EQ(ProjectFolder((base_ / "alias").string()).write("n", "", "n", false).is, Is::Failed);
    // Or moved away.
    const ProjectFolder project = folder();
    fs::rename(root_, base_ / "moved");
    EXPECT_EQ(project.write("n", "", "n", false).is, Is::Failed);
    EXPECT_FALSE(fs::exists(base_ / "moved" / "n"));
    EXPECT_FALSE(fs::exists(root_));
}

TEST_F(AgentFolder, OtherNamesAndExtrasOfAFileSurvive) {
    put("a", "a long old text");
    fs::create_hard_link(root_ / "a", root_ / "b");
    ASSERT_EQ(folder().write("a", sum("a long old text"), "short", false).is, Is::Done);
    EXPECT_EQ(get("b"), "short");
    ASSERT_EQ(folder().write("b", sum("short"), "longer than before", false).is, Is::Done);
    EXPECT_EQ(get("a"), "longer than before");
#ifdef __linux__
    put("c", "one");
    if (::setxattr((root_ / "c").c_str(), "user.note", "x", 1, 0) == 0) {
        const Change change = folder().write("c", sum("one"), "two", false);
        ASSERT_EQ(change.is, Is::Done) << change.error;
        EXPECT_EQ(get("c"), "two");
        EXPECT_EQ(::getxattr((root_ / "c").c_str(), "user.note", nullptr, 0), 1);
    }
#endif
    if (::geteuid() == 0) {
        return;   // everything is allowed
    }
    // A file that may be written in a folder that may not; and the other way round.
    put("fixed/d", "one");
    ::chmod((root_ / "fixed").c_str(), 0555);
    EXPECT_EQ(folder().write("fixed/d", sum("one"), "two", false).is, Is::Done);
    EXPECT_EQ(folder().write("fixed/new", "", "two", false).is, Is::Failed);
    ::chmod((root_ / "fixed").c_str(), 0755);
    EXPECT_EQ(get("fixed/d"), "two");
    put("locked", "one");
    ::chmod((root_ / "locked").c_str(), 0444);
    EXPECT_EQ(folder().write("locked", sum("one"), "two", false).is, Is::Failed);
    EXPECT_EQ(get("locked"), "one");
}

#ifdef __linux__
// "a full disk [changes] nothing": a real one of 64 KB, in a namespace of its own, so without root.
TEST_F(AgentFolder, AFullDiskChangesNothing) {
    constexpr int kSkipped = 77;
    const uid_t user = ::getuid();
    const gid_t group = ::getgid();
    const std::string big(200000, 'x');
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        const auto tell = [](const char* file, const std::string& text) { std::ofstream(file) << text; };
        if (::unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
            ::_exit(kSkipped);
        }
        tell("/proc/self/setgroups", "deny");
        tell("/proc/self/uid_map", std::to_string(user) + " " + std::to_string(user) + " 1");
        tell("/proc/self/gid_map", std::to_string(group) + " " + std::to_string(group) + " 1");
        if (::mount("none", root_.c_str(), "tmpfs", 0, "size=64k") != 0) {
            ::_exit(kSkipped);
        }
        put("a", "one");
        put("twice", "a text that is there");
        fs::create_hard_link(root_ / "twice", root_ / "other");
        const auto before = all();
        int wrong = 0;
        const auto expect = [&wrong](bool good, int bit) { wrong |= good ? 0 : bit; };
        expect(folder().write("a", sum("one"), big, false).is == Is::Failed, 1);
        expect(folder().write("deep/er/new", "", big, false).is == Is::Failed, 2);
        expect(folder().write("twice", sum("a text that is there"), big, false).is == Is::Failed, 4);
        expect(all() == before, 8);
        expect(folder().write("a", sum("one"), "fits", false).is == Is::Done, 16);
        ::_exit(wrong);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    if (WEXITSTATUS(status) == kSkipped) {
        GTEST_SKIP() << "no namespaces for users here";
    }
    EXPECT_EQ(WEXITSTATUS(status), 0) << "the bits that are set name the checks";
}
#endif

TEST_F(AgentFolder, TheListIsGitsOrAWalk) {
    put("main.cpp", "m");
    put("src/a.cpp", "a");
    put("src/notes.txt", "n");
    put("made.log", "l");
    put(".gitignore", "*.log\n");
    put("build2/CMakeCache.txt", "c");
    put("build2/gen.h", "g");
    put(".env", "secret");
    put("lib.o", "o");
    put(".codetools/x", "x");
    put(".codetools-0123456789abcdef", "a leftover");
    ::chmod((root_ / "main.cpp").c_str(), 0755);
    fs::create_symlink("main.cpp", root_ / "link");
    ::mkfifo((root_ / "pipe").c_str(), 0600);
    ProjectFolder::ListResult result;
    EXPECT_EQ(list(&result), (Names{"f .gitignore", "f made.log", "f src/a.cpp", "f src/notes.txt", "l link", "x main.cpp"}));
    EXPECT_FALSE(result.git);
    EXPECT_NE(result.note, "");

    const auto git = [this](const std::string& args) {
        const std::string command = "cd '" + root_.string() + "' && git -c user.name=t -c user.email=t@t " + args + " >/dev/null 2>&1";
        return std::system(command.c_str()) == 0;
    };
    if (!git("init")) {
        GTEST_SKIP() << "no git";
    }
    // A program that the repository's settings name isn't run.
    ASSERT_TRUE(git("config core.fsmonitor 'touch ran; false'"));
    ASSERT_TRUE(git("-c core.fsmonitor=false add main.cpp src/a.cpp .gitignore link lib.o"));
    fs::remove(root_ / "src/a.cpp");
    fs::remove(root_ / ".env");
    fs::create_directories(root_ / "inner");
    ASSERT_EQ(std::system(("git init '" + (root_ / "inner").string() + "' >/dev/null 2>&1").c_str()), 0);
    std::ofstream(root_ / "inner" / "i.txt") << "i";
    EXPECT_EQ(list(&result), (Names{"f .gitignore", "f lib.o", "f src/notes.txt", "l link", "m inner", "x main.cpp"}));
    EXPECT_TRUE(result.git);
    EXPECT_FALSE(fs::exists(root_ / "ran"));

    // A folder of the repository.
    std::vector<std::string> names;
    ProjectFolder((root_ / "src").string()).list(build::currentEnvironment(), kNever, [&names](const remote::Listed& file) { names.push_back(file.path); });
    EXPECT_EQ(names, (Names{"notes.txt"}));
}
