// remote/headers.h without a host: what its compiler says, its compile commands turned into the editors', and tar. test_remote_build.cpp has the rest.
#include <remote/headers.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

using namespace remote;

namespace {

const char* const kGcc = "Using built-in specs.\nTarget: x86_64-linux-gnu\n#include \"...\" search starts here:\n /not/this\n#include <...> search starts here:\n"
                         " /usr/lib/gcc/x86_64-linux-gnu/13/../../../../include/c++/13\n /usr/lib/gcc/x86_64-linux-gnu/13/include\n /usr/local/include\n /usr/include\nEnd of search list.\n"
                         "codetools 201703L __STDC_VERSION__\n /nor/this\n";

HostCommand command(const std::string& text, const std::string& file = "/w/src/a.cpp") {
    std::string error;
    const std::vector<HostCommand> all = readHostCommands("[{\"directory\": \"/w/src/out\", \"file\": \"" + file + "\", \"command\": \"" + text + "\"}]", error);
    EXPECT_EQ(all.size(), 1u) << error;
    return all.empty() ? HostCommand() : all.front();
}

std::string edited(const HostCommand& command, const std::string& builtin = "D:/clang") {
    std::string out;
    for (const std::string& arg : editorCommand(command, *HostCompiler::read(kGcc), builtin, [](const std::string& path, bool file) { return path == "/leave" ? std::string() : (file ? "F:" : "D:") + path; })) {
        out += (out.empty() ? "" : " ") + arg;
    }
    return out;
}

std::string entry(const std::string& name, const std::string& text, char type = '0', const std::string& link = "", const std::string& prefix = "") {
    std::string out(512, '\0');
    out.replace(0, name.size(), name);
    char size[13];
    std::snprintf(size, sizeof(size), "%011o", static_cast<unsigned>(text.size()));
    out.replace(124, 11, size, 11);
    out[156] = type;
    out.replace(157, link.size(), link);
    out.replace(257, 5, "ustar");
    out.replace(345, prefix.size(), prefix);
    out += text;
    out.resize((out.size() + 511) / 512 * 512);
    return out;
}

} // namespace

TEST(RemoteHeaders, ACompilerSaysWhereItLooks) {
    const std::optional<HostCompiler> gcc = HostCompiler::read(kGcc);
    ASSERT_TRUE(gcc);
    EXPECT_EQ(gcc->folders, (std::vector<std::string>{"/usr/include/c++/13", "/usr/lib/gcc/x86_64-linux-gnu/13/include", "/usr/local/include", "/usr/include"}));
    EXPECT_EQ(gcc->target, "x86_64-linux-gnu");
    EXPECT_EQ(gcc->standard, "gnu++17");
    EXPECT_FALSE(HostCompiler::read("sh: 1: c++: not found\n"));
    std::string bad = kGcc;
    bad.replace(bad.find("x86_64-linux-gnu\n#"), 16, "x -load evil.dll");
    EXPECT_FALSE(HostCompiler::read(bad)) << "it goes on a command line";
    EXPECT_TRUE(HostCompiler::isBuiltin("/usr/lib/llvm-18/lib/clang/18/include"));
    EXPECT_FALSE(HostCompiler::isBuiltin("/opt/conda/lib/gcc/x86_64-conda-linux-gnu/13/include/c++"));
}

TEST(RemoteHeaders, CommandsAreReadAsTheShellDoes) {
    const HostCommand c = command("/usr/bin/c++ -DNAME=\\\"\\\\\\\"a b\\\\\\\"\\\" '-DX=1 2' -I../include\\\\ x -c a.cpp");
    EXPECT_EQ(c.args, (std::vector<std::string>{"/usr/bin/c++", "-DNAME=\"a b\"", "-DX=1 2", "-I../include x", "-c", "a.cpp"}));
    std::string error;
    EXPECT_TRUE(readHostCommands("{\"a\": 1}", error).empty());
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(readHostCommands(std::string(100000, '['), error).empty());
}

TEST(RemoteHeaders, TheEditorsCommandNamesTheFilesHere) {
    EXPECT_EQ(edited(command("/usr/bin/c++ -DA=1 -I../lib -isystem /opt/x/include -isystem /usr/include -std=gnu++20 -Wall -c /w/src/a.cpp")),
              "clang++ --target=x86_64-linux-gnu -nostdinc -nostdinc++ -DA=1 -I D:/w/src/lib -isystem D:/opt/x/include -std=gnu++20 -Wall -isystem D:/usr/include/c++/13 -isystem D:/clang "
              "-isystem D:/usr/local/include -isystem D:/usr/include -idirafter D:/usr/lib/gcc/x86_64-linux-gnu/13/include -Wno-unknown-warning-option");
    // Its own standard, when none is asked for; its own built-in headers, when there are no others.
    const std::string plain = edited(command("c++ -c a.cpp"), "");
    EXPECT_NE(plain.find("-isystem D:/usr/lib/gcc/x86_64-linux-gnu/13/include -isystem"), std::string::npos) << plain;
    EXPECT_NE(plain.find(" -std=gnu++17 "), std::string::npos) << plain;
    EXPECT_EQ(edited(command("ccache /usr/bin/cc -c b.c", "/w/src/b.c")).rfind("clang --target", 0), 0u);
    EXPECT_NE(edited(command("clang++ -Xclang -include-pch -Xclang /w/p.pch -Xclang -include -Xclang /w/p.hxx -c a.cpp")).find("-include F:/w/p.hxx"), std::string::npos);
}

// The host isn't trusted, and gcc has flags that clang refuses.
TEST(RemoteHeaders, OnlyFlagsKnownHereAreKept) {
    const std::string line = edited(command("c++ -fplugin=/x.so -Xclang -load -Xclang /x.dll -ivfsoverlay /x.yaml @/x.rsp -B/x --config=/x.cfg -Werror -Werror=shadow -Wl,-x -fno-tree-vectorize -march=native "
                                            "-MF -DNOT -o -DNOR -O2 -g -I/leave -include-pch /x.gch -DYES -c a.cpp"));
    for (const char* bad : {"plugin", "load", "overlay", "/x.", "Werror", "-Wl", "vectorize", "native", "NOT", "NOR", "-O2", "leave", "-g "}) {
        EXPECT_EQ(line.find(bad), std::string::npos) << bad << " in " << line;
    }
    EXPECT_NE(line.find("-DYES"), std::string::npos) << line;
}

TEST(RemoteHeaders, TheCompilerIsAskedWithTheFlagsThatChangeItsAnswer) {
    const CompilerQuestion q = CompilerQuestion::of(command("ccache /opt/arm/g++ --sysroot /opt/root -m32 -DX -o -m64 -c a.cpp"));
    EXPECT_EQ(q.args, (std::vector<std::string>{"/opt/arm/g++", "--sysroot", "/opt/root", "-m32"}));
    EXPECT_EQ(q.language, "c++");
    EXPECT_EQ(CompilerQuestion::of(command("cc -c b.c", "/w/b.c")).language, "c");
    EXPECT_TRUE(CompilerQuestion::of(command("as x.s", "/w/x.s")).args.empty());
}

TEST(RemoteHeaders, ATarIsRead) {
    std::string tar = entry("/usr/include/a.h", "one") + entry("usr/include/b.h", "", '1', "/usr/include/a.h") + entry("dir", "", '5') + entry("c.h", std::string(600, 'c'), '0', "", "/long/way");
    std::vector<std::string> got;
    const auto keep = [&got](const std::string& path, const char* bytes, std::size_t size) {
        got.push_back(path + "=" + std::string(bytes, size > 3 ? 3 : size) + std::to_string(size));
        return true;
    };
    EXPECT_FALSE(readTar(tar, keep)) << "without an end it was cut short";
    got.clear();
    EXPECT_TRUE(readTar(tar + std::string(1024, '\0'), keep));
    EXPECT_EQ(got, (std::vector<std::string>{"/usr/include/a.h=one3", "/usr/include/b.h=one3", "/long/way/c.h=ccc600"}));
    EXPECT_FALSE(readTar(tar.substr(0, tar.size() - 512), keep));
    std::string bad = entry("a.h", "one");
    bad.replace(124, 11, "77777777777");
    EXPECT_FALSE(readTar(bad + std::string(1024, '\0'), keep)) << "a size past its end";
}
