// What terminal_run is built on: the shells that run one command (ide/terminal/Shell.h) and the watch for what it changes
// (ide/terminal/FolderWatch.h). The rest needs the IDE's window: guitest/codetools_command_tests.cpp.
#include <terminal/FolderWatch.h>
#include <terminal/PtySession.h>
#include <terminal/Shell.h>
#include <terminal/TerminalGrid.h>

#include <gtest/gtest.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

class Folder {
public:
    Folder() : path(fs::canonical(fs::temp_directory_path()) / ("command_run_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64()))) {
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    void write(const std::string& name, const std::string& text = "x") const {
        fs::create_directories((path / name).parent_path());
        std::ofstream(path / name, std::ios::binary) << text;
    }
    const fs::path path;
};

struct Ran {
    int code = -1;
    std::string text;
};

Ran run(PtyOptions options, const fs::path& folder) {
    options.cwd = folder;
    options.size = {200, 30};
    TerminalGrid grid(options.size);
    std::promise<int> ended;
    PtySession session;
    std::string error;
    EXPECT_TRUE(session.start(options, [&](std::string_view bytes, bool) { grid.write(bytes); }, [&](int code) { ended.set_value(code); }, error)) << error;
    std::future<int> code = ended.get_future();
    if (!error.empty() || code.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
        ADD_FAILURE() << "did not end";
        return {};
    }
    std::string text = grid.text({0, 0}, {grid.lineCount() - 1, options.size.columns});
    text.erase(text.find_last_not_of(" \n") + 1);
    return {code.get(), text};
}

std::string listed(FolderWatch& watch, const fs::path& folder, bool* incomplete = nullptr) {
    std::promise<FolderChanges> done;
    watch.finish([&](FolderChanges changes) { done.set_value(std::move(changes)); });
    std::string out;
    const FolderChanges changes = done.get_future().get();
    for (const FolderChanges::File& file : changes.files) {
        out += (out.empty() ? "" : " ") + std::string(file.deleted ? "-" : "") + file.path.lexically_relative(folder).generic_u8string();
    }
    if (incomplete != nullptr) {
        *incomplete = changes.incomplete;
    }
    return out;
}

} // namespace

TEST(CommandRunShells, PowerShellEndsWithTheCommandsCode) {
    const Folder folder;
    const auto power = [&](const std::string& command) { return run(powerShellRun(command, build::currentEnvironment()), folder.path); };
    EXPECT_EQ(power("cmd /c exit 7").code, 7);
    EXPECT_EQ(power("cmd /c exit -5").code, -5);
    EXPECT_EQ(power("Get-Item no_such_file").code, 1);
    EXPECT_EQ(power("exit 9").code, 9);
    EXPECT_EQ(power("if (").code, 1);
    Ran ran = power("Write-Output \"a  'b'\"  # a note");
    EXPECT_EQ(ran.code, 0);
    EXPECT_EQ(ran.text, "a  'b'");
    ran = power("[pscustomobject]@{first=1;second=2}");
    EXPECT_EQ(ran.code, 0);
    EXPECT_NE(ran.text.find("second"), std::string::npos) << "a table PowerShell prints late: " << ran.text;
    ran = power("cmd /c echo hi `");
    EXPECT_EQ(ran.text, "hi") << "what ends the script does not join the command";
    EXPECT_EQ(power("Write-Output one\nWrite-Output two").text, "one\ntwo");
}

TEST(CommandRunShells, CommandPromptEndsWithTheCommandsCode) {
    const Folder folder;
    folder.write("planted.bat", "@echo planted\r\n");
    const auto prompt = [&](const std::string& command) { return run(commandPromptRun(command, build::currentEnvironment()), folder.path); };
    EXPECT_EQ(prompt("exit 7").code, 7);
    Ran ran = prompt("echo \"a b\" & echo c");
    EXPECT_EQ(ran.code, 0);
    EXPECT_EQ(ran.text, "\"a b\"\nc");
    ran = prompt("planted");
    EXPECT_NE(ran.code, 0) << "not from the current folder unless it says so: " << ran.text;
    EXPECT_EQ(prompt(".\\planted").text, "planted");
}

TEST(FolderWatch, ListsWhatChanged) {
    const Folder folder;
    for (const char* name : {"kept.txt", "edited.txt", "gone.txt", ".git/index", "out/a.obj", "cmake/x.obj", "sub/deep/old.txt", "from.txt"}) {
        folder.write(name);
    }
    folder.write("cmake/CMakeCache.txt");
    FolderWatch watch;
    watch.start(folder.path, {folder.path / "out"});
    folder.write("edited.txt", "more");
    fs::remove(folder.path / "gone.txt");
    folder.write("new.txt");
    folder.write("sub/deep/old.txt", "newer");
    folder.write("fresh/a.txt");
    folder.write("passing.txt");
    fs::remove(folder.path / "passing.txt");
    fs::rename(folder.path / "from.txt", folder.path / "to.txt");
    for (const char* name : {".git/index", "sub/.git/HEAD", "out/a.obj", "cmake/x.obj", "made/CMakeCache.txt", "made/y/z.obj"}) {
        folder.write(name, "changed");
    }
    bool incomplete = true;
    EXPECT_EQ(listed(watch, folder.path, &incomplete), "edited.txt fresh/a.txt -from.txt -gone.txt new.txt sub/deep/old.txt to.txt");
    EXPECT_FALSE(incomplete);

    // Again, and nothing of the run before.
    watch.stop();
    watch.start(folder.path, {});
    EXPECT_EQ(listed(watch, folder.path), "");
}

TEST(FolderWatch, WalksWhenWindowsDroppedSome) {
    const Folder folder;
    folder.write("before.txt");
    ::Sleep(30);
    FolderWatch watch;
    watch.start(folder.path, {});
    // Far more than the buffer holds; whether some are dropped is up to timing, that they are all listed is not.
    const std::string longName(100, 'n');
    for (int i = 0; i < 3000; ++i) {
        folder.write(longName + std::to_string(i));
    }
    const std::string all = listed(watch, folder.path);
    EXPECT_EQ(static_cast<int>(std::count(all.begin(), all.end(), ' ')) + 1, 3000);
    EXPECT_EQ(all.find("before.txt"), std::string::npos);
}

TEST(FolderWatch, AFolderThatCannotBeWatchedIsIncomplete) {
    const Folder folder;
    FolderWatch watch;
    watch.start(folder.path / "none", {});
    bool incomplete = false;
    EXPECT_EQ(listed(watch, folder.path, &incomplete), "");
    EXPECT_TRUE(incomplete);
    watch.start(folder.path, {});
    watch.stop();   // with no answer
}
