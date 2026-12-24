// Which commands terminal_run may run unasked, and how one is shown (ide/terminal/CommandMatch.h).
#include <terminal/CommandMatch.h>

#include <build/process.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace codetools;
namespace fs = std::filesystem;

namespace {

using Words = std::vector<std::string>;

bool matches(const std::string& entry, const std::string& command, const char* profile = "PowerShell") {
    return sameCommand({profile, entry}, {profile, command});
}

} // namespace

TEST(CommandMatch, WordsAndQuotes) {
    EXPECT_EQ(plainCommand("cmake --build out/x"), (Words{"cmake", "--build", "out/x"}));
    EXPECT_EQ(plainCommand("  cmake\t--build   out "), (Words{"cmake", "--build", "out"}));
    EXPECT_EQ(plainCommand("out\\my_tests.exe --gtest_filter=A.*:B.*"), (Words{"out\\my_tests.exe", "--gtest_filter=A.*:B.*"}));
    EXPECT_EQ(plainCommand("cmake --build \"out dir\""), (Words{"cmake", "--build", "out dir"}));
    EXPECT_EQ(plainCommand("\"C:\\Program Files\\x\\t.exe\" a"), (Words{"C:\\Program Files\\x\\t.exe", "a"}));
    for (const char* command : {"", "   ", "\"", "cmake \"out", "cmake \"\"", "cmake a\"b\"", "cmake \"a\"b", "cmake \"dir\\\" x\"", "cmake 'out dir'"}) {
        EXPECT_FALSE(plainCommand(command)) << command;
    }
}

TEST(CommandMatch, OnlyTheWholeCommandMatches) {
    EXPECT_TRUE(matches("cmake --build .", "cmake  --build ."));
    EXPECT_TRUE(matches("cmake --build out", "cmake --build \"out\""));
    EXPECT_FALSE(matches("cmake --build", "cmake --build ."));
    EXPECT_FALSE(matches("cmake --build .", "cmake --build . --target x"));
    EXPECT_FALSE(matches("cmake --build .", "cmake --build"));
    EXPECT_FALSE(matches("cmake --build a b", "cmake --build \"a b\""));
    EXPECT_FALSE(matches("cmake --build A", "cmake --build a"));
    EXPECT_FALSE(sameCommand({"PowerShell", "cmake -E x"}, {"Command Prompt", "cmake -E x"}));
    EXPECT_FALSE(matches("t *", "t a")) << "a * is itself, not a pattern";
}

TEST(CommandMatch, NothingAShellReadsAsMore) {
    for (const char* rest : {"& del x", "&& del x", "| x", "|| x", "; x", "\nx", "\r\nx", "\rx", "> f", ">> f", "2>&1", "< f", "`x`", "$(x)", "$x", "$env:X",
                             "(calc)", "@(x)", "@x", "{x}", "%X%", "^& x", "!X!", "# x", "a,b", "~", "[x]", "'x'", "?", "\x01", "\x1b[2J",
                             "\xE2\x80\x9C x", "\xC2\xA0x", "\xE2\x80\xAEx"}) {
        const std::string command = std::string("cmake --build . ") + rest;
        EXPECT_FALSE(plainCommand(command)) << command;
        EXPECT_FALSE(matches("cmake --build .", command)) << command;
        EXPECT_FALSE(matches(command, command)) << "nor as an entry: " << command;
        EXPECT_FALSE(sameCommand({"Command Prompt", command}, {"Command Prompt", command})) << command;
    }
    const std::string nul = std::string("cmake --build .") + '\0' + " x";
    EXPECT_FALSE(plainCommand(nul));
    for (const char* joined : {"cmake --build .&del", "cmake --build .;del", "cmake --build .|x", "cmake --build .>f"}) {
        EXPECT_FALSE(plainCommand(joined)) << joined;
    }
}

TEST(CommandMatch, ShellsBuiltInsAndAliasesAreAlwaysAskedAbout) {
    for (const char* command : {"powershell -EncodedCommand ZQ==", "pwsh -enc ZQ==", "powershell.exe -File x.ps1", "PowerShell -e ZQ==", "cmd /c dir",
                                "C:\\Windows\\System32\\cmd.exe /c x", "bash x.sh", "wscript x.js", "rundll32 x", "dir", "del x", "echo hi", "start x",
                                "curl x", "sort x", "where x", "set X=1", "cd out", "tool -EncodedCommand x", "tool -enco x", "tool /encodedcommand x"}) {
        EXPECT_FALSE(plainCommand(command)) << command;
    }
    EXPECT_TRUE(plainCommand("tool -e x"));
    EXPECT_TRUE(plainCommand("cmake -E echo x"));
}

TEST(CommandMatch, NetworkPathsAreAlwaysAskedAbout) {
    for (const char* command : {"\\\\server\\share\\t.exe", "t \\\\server\\share", "t //server/share", "t --out=\\\\server\\x", "t \\/server/x", "t /\\server/x",
                                "t \"\\\\server\\a b\"", "t https://example.com", "t \\\\?\\UNC\\server\\x"}) {
        EXPECT_FALSE(plainCommand(command)) << command;
    }
}

TEST(CommandMatch, TheProgramIsAnExeOnThisComputer) {
    const fs::path base = fs::temp_directory_path() / "codetools_command_match";
    fs::remove_all(base);
    for (const char* file : {"folder/tool.exe", "folder/planted.exe", "folder/run.bat", "folder/sub/t.exe", "bin/found.exe", "bin/batch.cmd"}) {
        fs::create_directories((base / file).parent_path());
        std::ofstream(base / file) << "x";
    }
    const build::Environment env{{"PATH", ".;" + (base / "bin").u8string()}};
    const fs::path folder = base / "folder";
    EXPECT_EQ(programOf("found", folder, env), (base / "bin/found.exe").make_preferred());
    EXPECT_EQ(programOf("found.exe", folder, env), (base / "bin/found.exe").make_preferred());
    EXPECT_EQ(programOf("sub/t.exe", folder, env), (folder / "sub/t.exe").make_preferred());
    EXPECT_EQ(programOf(".\\sub\\t", folder, env), (folder / "sub/t.exe").make_preferred());
    EXPECT_EQ(programOf((base / "bin/found.exe").u8string(), folder, env), (base / "bin/found.exe").make_preferred());
    for (const char* word : {"planted", "planted.exe", "run.bat", "sub/none", "run", "./run.bat", "batch.cmd", "batch", "C:tool.exe", "\\tool.exe"}) {
        EXPECT_TRUE(programOf(word, folder, env).empty()) << word;
    }
    fs::remove_all(base);
}

TEST(CommandMatch, WhatTheUserIsShownHidesNothing) {
    EXPECT_EQ(shownCommand("cmake --build . & del \"x\""), "cmake --build . & del \"x\"");
    EXPECT_EQ(shownCommand("a\nb\tc\x1b[2J"), "a<U+000A>b<U+0009>c<U+001B>[2J");
    EXPECT_EQ(shownCommand("a\xE2\x80\xAE" "b\xE2\x80\x8B" "c\xC2\xA0" "d"), "a<U+202E>b<U+200B>c<U+00A0>d");
    EXPECT_EQ(shownCommand("\xE2\x80\x9Cq\xE2\x80\x9D \xE2\x80\x93x"), "<U+201C>q<U+201D> <U+2013>x") << "PowerShell takes these for quotes and a dash";
    EXPECT_EQ(shownCommand("caf\xC3\xA9 \xE6\x97\xA5"), "caf\xC3\xA9 \xE6\x97\xA5");
    EXPECT_EQ(shownCommand("a\xFF" "b\xE2\x80"), "a<byte FF>b<byte E2><byte 80>");
    EXPECT_EQ(shownCommand("\xF3\xA0\x81\x81"), "<U+E0041>") << "tag characters";
}

TEST(CommandMatch, ANetworkPathIsNoticed) {
    for (const char* command : {"dir \\\\server\\share", "type //server/share/x", "copy \"\\\\server\\share\\a b\" .", "tool --out=\\\\server\\share"}) {
        EXPECT_TRUE(namesNetworkPath(command)) << command;
    }
    for (const char* command : {"dir C:\\code\\x", "cmake --build out/ninja", "echo a / b"}) {
        EXPECT_FALSE(namesNetworkPath(command)) << command;
    }
}
