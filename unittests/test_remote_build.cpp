// remote/cmakebackend.h: a CMake project built on the host, through BuildSession as the IDE does it, with the real cmake and g++ in WSL. And what needs
// no host: the presets as they are there, and reading its compiler's output.
#include "remotehost.h"
#include "tempfolder.h"

#include <remote/cmakebackend.h>
#include <remote/debuggers.h>
#include <remote/savegate.h>

#include <cpptools/compileflags.h>
#include <cpptools/parser.h>

#include <build/presets.h>
#include <build/session.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace remote;
using namespace remotehost;
namespace fs = std::filesystem;

namespace {

const char* const kPresets = R"({"version": 3, "configurePresets": [
  {"name": "win", "generator": "Ninja", "binaryDir": "${sourceDir}/out/win", "condition": {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows"}},
  {"name": "linux", "displayName": "Linux Debug", "generator": "Ninja", "binaryDir": "${sourceDir}/out/${presetName}", "cacheVariables": {"CMAKE_BUILD_TYPE": "Debug"},
   "condition": {"type": "equals", "lhs": "${hostSystemName}", "rhs": "Linux"}},
  {"name": "home", "generator": "Ninja", "binaryDir": "$env{HOME}/b/../c"},
  {"name": "other", "generator": "Ninja", "binaryDir": "$env{SOMEWHERE}/b"}
]})";

// kPresets, with "linux" for the host the tests run on.
std::string hostPresets() {
    std::string text = kPresets;
    return onMac() ? text.replace(text.rfind("\"Linux\""), 7, "\"Darwin\"") : text;
}

std::string outputOf(const build::BuildSession& session) {
    std::size_t next = 0;
    std::string all;
    for (const std::string& line : session.output(session.status().firstLine, next)) {
        all += line + "\n";
    }
    return all;
}

} // namespace

TEST(RemotePresets, AreReadAsCMakeHasThemThere) {
    const TempFolder f("presets");
    f.write("CMakePresets.json", kPresets);
    const build::PresetHost host{"Linux", "/home/me/w/src", {{"HOME", "/home/me"}}};
    const build::Presets presets = build::loadPresets(f.path(), &host);
    ASSERT_EQ(presets.choices().size(), 3u);
    EXPECT_EQ(presets.choices()[0].id, "linux");
    EXPECT_EQ(presets.findConfigure("linux")->hostBinaryDir, "/home/me/w/src/out/linux");
    EXPECT_EQ(presets.findConfigure("linux")->binaryDir, (f.path() / "out" / "linux").lexically_normal());
    EXPECT_EQ(presets.findConfigure("home")->hostBinaryDir, "/home/me/c");
    EXPECT_EQ(presets.findConfigure("other")->hostBinaryDir, "/home/me/w/src/$env{SOMEWHERE}/b") << "not known";
    const build::Presets here = build::loadPresets(f.path());
    EXPECT_EQ(here.choices()[0].id, "win");
    EXPECT_EQ(here.findConfigure("win")->hostBinaryDir, "");
}

TEST(RemoteOutput, TheHostsFileNamesBecomeOursAndItsOwnFilesAreAskedFor) {
    std::vector<std::string> fetched;
    HostOutputParser parser(PathMap("D:/my app", "/home/me/w/src"), "/home/me/w/src/out/linux", "D:/cache", [&fetched](const std::vector<std::string>& files) { fetched = files; });
    const auto one = [&parser](const std::string& line) {
        const std::vector<build::Diagnostic> found = parser.feed(line);
        EXPECT_EQ(found.size(), 1u) << line;
        return found.empty() ? build::Diagnostic() : found.front();
    };
    build::Diagnostic d = one("/home/me/w/src/lib/a.cpp:3:7: error: 'x' was not declared in this scope");
    EXPECT_EQ(d.file, fs::path("D:\\my app\\lib\\a.cpp"));
    EXPECT_EQ(d.line, 3u);
    EXPECT_EQ(d.column, 7u);
    EXPECT_EQ(d.message, "'x' was not declared in this scope");
    EXPECT_EQ(one("../../main.cpp:4:1: warning: unused").file, fs::path("D:\\my app\\main.cpp")) << "relative to the build folder";
    EXPECT_EQ(one("/usr/include/c++/13/bits/stl.h:9:2: error: no").file, fs::path("D:\\cache\\usr\\include\\c++\\13\\bits\\stl.h"));
    d = one("/usr/bin/ld: main.cpp:(.text+0x9): undefined reference to `helper()'");
    EXPECT_EQ(d.message, "main.cpp: undefined reference to `helper()'");
    EXPECT_EQ(d.tool, "linker");
    EXPECT_TRUE(parser.feed("[1/2] Building CXX object CMakeFiles/a.dir/main.cpp.o").empty());
    EXPECT_TRUE(parser.feed("CMake Error at CMakeLists.txt:5 (add_executable):").empty());
    EXPECT_TRUE(parser.feed("  Cannot find source file: /home/me/w/src/none.cpp").empty());
    const std::vector<build::Diagnostic> cmake = parser.finish();
    ASSERT_EQ(cmake.size(), 1u);
    EXPECT_EQ(cmake[0].file, fs::path("D:\\my app\\CMakeLists.txt"));
    EXPECT_NE(cmake[0].message.find("D:/my app/none.cpp"), std::string::npos) << cmake[0].message;
    EXPECT_EQ(fetched, (std::vector<std::string>{"/usr/include/c++/13/bits/stl.h"}));
    EXPECT_EQ(*parser.shown("cd /home/me/w/src/x && /home/me/w/src2"), "cd D:/my app/x && /home/me/w/src2");
    // Names that would mean something else here.
    for (const char* bad : {"/usr/a:b", "/usr/a\\..\\..\\b", "/usr/aux.h", "/usr/a ", "/usr/NUL"}) {
        EXPECT_EQ(HostOutputParser::copyOf("D:/cache", bad), fs::path()) << bad;
    }
    EXPECT_EQ(HostOutputParser::copyOf("D:/cache", "/../../x"), fs::path("D:/cache/x"));
}

class RemoteBuild : public testing::Test {
protected:
    void SetUp() override {
        NEEDS_AGENT();
        if (!onMac() && (wsl("command -v cmake") == "" || wsl("command -v g++") == "" || wsl("command -v ninja") == "")) {
            GTEST_SKIP() << "no cmake, ninja or g++ in WSL";
        }
        // The user's own ~/.zprofile, which may have Homebrew, isn't in this home folder.
        host_ = std::make_unique<Connected>(wslHost(), home_.folder(), AGENT_PROGRAMS, true,
                                            onMac() ? std::vector<std::string>{"/opt/homebrew/bin", "/usr/local/bin"} : std::vector<std::string>());
        ASSERT_TRUE(host_->started()) << host_->problem;
        project_.write("CMakePresets.json", hostPresets());
        project_.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_library(helper STATIC lib/helper.cpp)\nadd_executable(tiny main.cpp)\n"
                                         "target_link_libraries(tiny PRIVATE helper)\n");
        project_.write("lib/helper.cpp", "int helper() { return 7; }\n");
        project_.write("main.cpp", "#include <cstdio>\nint helper();\nint main() {\n    std::printf(\"seven %d\\n\", helper());\n}\n");
        use();
    }
    void use() {
        RemoteCMakeBackend::Options options;
        options.folder = project_.path();
        options.host = "Here";
        options.info.system = hostSystem();
        options.info.machine = hostMachine();
        options.info.home = home_.folder();
        options.agent = std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent);
        options.work = "proj";
        options.builtinHeaders = CLANG_HEADERS;
        session_.setFolder(project_.path(), std::make_shared<RemoteCMakeBackend>(options));
        ASSERT_TRUE(session_.select("linux"));
    }
    build::Status run(build::Action action, const std::string& target = "all") {
        std::string error;
        EXPECT_TRUE(session_.start(action, target, error)) << error;
        EXPECT_TRUE(session_.waitIdle(std::chrono::seconds(90)));
        return session_.status();
    }
    std::string there(const std::string& script) { return wsl("cd " + home_.folder() + "/.codetools/work/proj/src && " + script); }

    const Home home_;
    const TempFolder project_{"build"};
    std::unique_ptr<Connected> host_;
    build::BuildSession session_;   // ends first
};

// "A compile error on Linux is a squiggle on Windows": the problem has this computer's file, line and column.
TEST_F(RemoteBuild, AnErrorThereIsAProblemInTheFileHere) {
    project_.write("lib/helper.cpp", "#include <vector>\n#ifndef _WIN32\nint helper() { return missing; }\n#endif\n");
    project_.write("out/win/CMakeCache.txt", "this computer's");
    build::Status status = run(build::Action::Build);
    EXPECT_FALSE(status.succeeded);
    EXPECT_EQ(status.host, "Here");
    std::vector<build::Diagnostic> problems = session_.diagnostics();
    problems.erase(std::remove_if(problems.begin(), problems.end(), [](const build::Diagnostic& d) { return d.severity != build::Severity::Error; }), problems.end());
    ASSERT_EQ(problems.size(), 1u) << outputOf(session_);
    EXPECT_EQ(problems[0].file, (project_.path() / "lib" / "helper.cpp"));
    EXPECT_EQ(problems[0].line, 3u);
    EXPECT_EQ(problems[0].column, 23u);
    EXPECT_NE(problems[0].message.find("missing"), std::string::npos) << problems[0].message;
    EXPECT_NE(outputOf(session_).find(project_.path().generic_u8string() + "/lib/helper.cpp:3:23"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(there("ls out"), "linux") << "this computer's build folder isn't sent";

    // Fixed: only that file goes, nothing is configured again, and what it makes runs there.
    project_.write("lib/helper.cpp", "int helper() { return 7; }\n");
    status = run(build::Action::Build);
    EXPECT_TRUE(status.succeeded) << outputOf(session_);
    EXPECT_NE(outputOf(session_).find("1 sent, 0 deleted"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(outputOf(session_).find("--preset linux"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(there("out/linux/tiny"), "seven 7");
    EXPECT_FALSE(fs::exists(project_.path() / "out" / "linux"));

    // The targets, from the copy of CMake's reply here; the programs are the host's.
    const std::vector<build::TargetInfo> targets = session_.targets();
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].name, "tiny");
    EXPECT_EQ(targets[0].type, "executable");
    EXPECT_EQ(targets[0].artifact, home_.folder() + "/.codetools/work/proj/src/out/linux/tiny");
    EXPECT_EQ(targets[1].name, "helper");
    EXPECT_TRUE(fs::exists(project_.path() / ".codetools" / "remote" / "Here" / "linux" / "compile_commands.host.json"));
    EXPECT_EQ(run(build::Action::Build).succeeded, true);
    EXPECT_NE(outputOf(session_).find("0 sent, 0 deleted"), std::string::npos) << outputOf(session_);
    EXPECT_TRUE(run(build::Action::Rebuild, "helper").succeeded);
    EXPECT_TRUE(run(build::Action::Clean).succeeded);
    EXPECT_EQ(there("ls out/linux/tiny 2>/dev/null || echo gone"), "gone");
    EXPECT_FALSE(run(build::Action::Installer).succeeded);

    // The next connection knows them before anything runs.
    use();
    for (int i = 0; i < 100 && session_.targets().empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_EQ(session_.targets().size(), 2u);
}

// RH-5: "No false errors in a POSIX source file", with the host's headers, what its build generates, and the flags only gcc knows.
TEST_F(RemoteBuild, TheEditorsReadLinuxCodeAsTheHostDoes) {
    NOT_ON_A_MAC("its headers don't reach the editors yet");
    project_.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny C CXX)\nconfigure_file(version.h.in made/version.h)\n"
                                     "add_executable(tiny main.cpp plain.c)\ntarget_include_directories(tiny PRIVATE ${CMAKE_BINARY_DIR}/made include)\n"
                                     "target_compile_definitions(tiny PRIVATE \"NAME=\\\"a b\\\"\")\n"
                                     "target_compile_options(tiny PRIVATE -Wall -Werror -Wduplicated-cond -fno-tree-vectorize -march=native)\n"
                                     "target_precompile_headers(tiny PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${CMAKE_SOURCE_DIR}/include/all.h>)\n");
    project_.write("version.h.in", "#define VERSION 1\n");
    project_.write("include/all.h", "#pragma once\n#include <string>\n");
    project_.write("include/plain.h", "#pragma once\n#include <stddef.h>\nstatic inline int *made(void *from) { return from; }\n");
    const std::string code = "#include <arpa/inet.h>\n#include <dirent.h>\n#include <fcntl.h>\n#include <filesystem>\n#include <immintrin.h>\n#include <iostream>\n#include <map>\n#include <netdb.h>\n"
                             "#include <pthread.h>\n#include <regex>\n#include <signal.h>\n#include <spawn.h>\n#include <sys/epoll.h>\n#include <sys/mman.h>\n#include <sys/socket.h>\n#include <sys/wait.h>\n"
                             "#include <termios.h>\n#include <thread>\n#include <unistd.h>\n#include <vector>\n#include \"version.h\"\n"
                             "#ifndef __linux__\n#error not Linux\n#endif\n#ifdef _WIN32\n#error Windows\n#endif\n"
                             "int main() {\n    const std::string name = NAME;\n    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);\n    __m128i four = _mm_set1_epi32(VERSION);\n"
                             "    std::thread t([] { ::usleep(1); });\n    t.join();\n    std::cout << name << ::getpid() << _mm_cvtsi128_si32(four) << std::filesystem::exists(\"/proc\");\n    return ::close(fd);\n}\n";
    project_.write("main.cpp", code);
    project_.write("plain.c", "#include <stdlib.h>\n#include <unistd.h>\n#include \"plain.h\"\nint class(void) {\n    int *numbers = malloc(4);\n    free(made(numbers));\n    return isatty(0);\n}\n");

    EXPECT_TRUE(run(build::Action::Build).succeeded) << outputOf(session_);
    const auto settled = [this](std::uint64_t past) {
        for (int i = 0; i < 600; ++i) {
            const build::HostEditing now = session_.backend()->editing();
            if (now.revision > past && !now.database.empty()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    };
    const auto began = std::chrono::steady_clock::now();
    ASSERT_TRUE(settled(0)) << session_.backend()->editing().note;
    std::cout << "headers: " << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count() << " ms; " << session_.backend()->editing().note << "\n";
    const fs::path here = project_.path() / ".codetools" / "remote" / "Here";
    EXPECT_EQ(session_.backend()->editing().database, here / "linux");

    cpptools::setProjectCompileDatabase(project_.path().string(), (here / "linux").string(), true);
    const auto errors = [this](const std::string& file, const std::string& text) {
        const cpptools::CompileFlags flags = cpptools::compileFlagsFor((project_.path() / file).string());
        EXPECT_TRUE(flags.forHost);
        cpptools::Session session;
        std::string out;
        for (const cpptools::Diagnostic& d : session.update((project_.path() / file).string(), text, flags.args).diagnostics) {
            out += d.message + "\n";
        }
        return out;
    };
    const auto textOf = [this](const std::string& file) {
        std::ifstream in(project_.path() / file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    EXPECT_EQ(errors("main.cpp", code), "");
    EXPECT_NE(errors("main.cpp", code + "int bad = missing;\n").find("missing"), std::string::npos) << "a real one is still one";
    EXPECT_EQ(errors("plain.c", textOf("plain.c")), "") << "as C";
    EXPECT_EQ(errors("new.cpp", "#include <sys/inotify.h>\nint watcher = inotify_init();\n"), "") << "not built yet, and a header nothing used before";
    const fs::path vector = here / "files" / "usr" / "include" / "c++";
    ASSERT_TRUE(fs::exists(vector));

    // Again: nothing to copy. Then only what the build makes is another.
    const std::uint64_t first = session_.backend()->editing().revision;
    EXPECT_TRUE(run(build::Action::Build).succeeded);
    project_.write("version.h.in", "#define VERSION 22\n");
    EXPECT_TRUE(run(build::Action::Build).succeeded) << outputOf(session_);
    ASSERT_TRUE(settled(first)) << session_.backend()->editing().note;
    EXPECT_EQ(session_.backend()->editing().revision, first + 1);
    EXPECT_NE(session_.backend()->editing().note.find("with 1 new or changed headers"), std::string::npos) << session_.backend()->editing().note;
    EXPECT_EQ(textOf(".codetools/remote/Here/linux/generated/made/version.h"), "#define VERSION 22\n");

    // Another preset has nothing yet.
    ASSERT_TRUE(session_.select("home"));
    EXPECT_TRUE(session_.backend()->editing().database.empty());
    cpptools::setProjectCompileDatabase("", "");
}

// A cloned repository may bring a .codetools of its own, with a link in it.
TEST_F(RemoteBuild, NothingIsWrittenThroughALinkInTheCache) {
    NOT_ON_A_MAC("its headers don't reach the editors yet");
    const TempFolder elsewhere("elsewhere");
    const fs::path here = project_.path() / ".codetools" / "remote" / "Here";
    fs::create_directories(here);
    ASSERT_EQ(std::system(("mklink /J \"" + (here / "files").string() + "\" \"" + elsewhere.path().string() + "\" >nul").c_str()), 0);
    project_.write("lib/helper.cpp", "#include <memory>\nstruct A { A(int); };\nstd::unique_ptr<A> a = std::make_unique<A>(\"x\", 2);\nint helper() { return 7; }\n");
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    for (int i = 0; i < 300 && session_.backend()->editing().note.find("can't") == std::string::npos && session_.backend()->editing().revision == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EXPECT_NE(session_.backend()->editing().note.find("leads out of the project"), std::string::npos) << session_.backend()->editing().note;
    EXPECT_TRUE(session_.backend()->editing().database.empty());
    EXPECT_TRUE(fs::is_empty(elsewhere.path()));
    fs::remove(here / "files");
}

TEST_F(RemoteBuild, AProblemInAHeaderOfTheHostOpensACopyOfIt) {
    project_.write("lib/helper.cpp", "#include <memory>\nstruct A { A(int); };\nstd::unique_ptr<A> a = std::make_unique<A>(\"x\", 2);\nint helper() { return 7; }\n");
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    const fs::path copies = project_.path() / ".codetools" / "remote" / "Here" / "files";
    const fs::path files = onMac() ? copies : copies / "usr" / "include";
    bool found = false;
    for (const build::Diagnostic& d : session_.diagnostics()) {
        if (d.file.u8string().rfind(files.u8string(), 0) == 0) {
            found = true;
            EXPECT_GT(fs::file_size(d.file), 1000u);
            EXPECT_EQ(fs::status(d.file).permissions() & fs::perms::owner_write, fs::perms::none);
        }
    }
    EXPECT_TRUE(found) << outputOf(session_);
}

// "Cancel leaves nothing running there"
TEST_F(RemoteBuild, CancelLeavesNothingRunningThere) {
    project_.write("CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(tiny CXX)\nadd_custom_target(slow ALL COMMAND sh ${CMAKE_SOURCE_DIR}/slow.sh)\n");
    project_.write("slow.sh", "sleep 7654 &\nsleep 7654\n");
    std::string error;
    ASSERT_TRUE(session_.start(build::Action::Build, "all", error)) << error;
    const auto sleeps = []() { return wsl("pgrep -fx 'sleep 7654' | wc -l | tr -d ' '"); };
    for (int i = 0; i < 100 && sleeps() != "2"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ASSERT_EQ(sleeps(), "2") << outputOf(session_);
    session_.cancel();
    ASSERT_TRUE(session_.waitIdle(std::chrono::seconds(20)));
    EXPECT_TRUE(session_.status().cancelled);
    EXPECT_EQ(sleeps(), "0");
    EXPECT_EQ(wsl("pgrep -f " + home_.folder() + "/.codetools/[w]ork | wc -l | tr -d ' '"), "0");

    // The connection goes while it builds: the build ends and says so, and nothing is left either.
    ASSERT_TRUE(session_.start(build::Action::Build, "all", error)) << error;
    for (int i = 0; i < 100 && sleeps() != "2"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    host_->agent.stop();
    ASSERT_TRUE(session_.waitIdle(std::chrono::seconds(20)));
    EXPECT_FALSE(session_.status().succeeded);
    EXPECT_FALSE(session_.diagnostics().empty());
    for (int i = 0; i < 50 && sleeps() != "0"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EXPECT_EQ(sleeps(), "0");
}

TEST_F(RemoteBuild, WhatCantBeBuiltThereSaysWhy) {
    ASSERT_TRUE(session_.select("home"));
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    EXPECT_NE(outputOf(session_).find("codetools builds only inside"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(wsl("ls -A " + home_.folder() + "/.codetools"), "agent") << "nothing was sent";
    ASSERT_TRUE(session_.select("linux"));
    ASSERT_TRUE(run(build::Action::Configure).succeeded) << outputOf(session_);
    there("echo mine > main.cpp");
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    EXPECT_NE(outputOf(session_).find("changed on Here: main.cpp"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(there("cat main.cpp"), "mine");

    // The IDE reads the folder's files again before each build: still on the host.
    session_.setFolder(project_.path());
    EXPECT_EQ(session_.backend()->host(), "Here");
    // A folder without presets has the defaults there too.
    there("rm main.cpp");
    fs::remove(project_.path() / "CMakePresets.json");
    session_.setFolder(project_.path());
    ASSERT_EQ(session_.selected(), "default-debug");
    EXPECT_TRUE(run(build::Action::Build).succeeded) << outputOf(session_);
    EXPECT_EQ(there("out/build/default-debug/tiny"), "seven 7");
}

// RH-6d: a folder opened on the host is built where it is. Nothing is pushed.
class RemoteBuildInPlace : public RemoteBuild {
protected:
    void SetUp() override {
        RemoteBuild::SetUp();
        if (IsSkipped() || HasFatalFailure()) {
            return;
        }
        NOT_ON_A_MAC("RH-6 wasn't tried there");
        // What the copy here has, there.
        there("mkdir -p lib && cp $(wslpath -u '" + project_.path().generic_u8string() + "')/CMake* .");
        there("printf 'int helper() { return missing; }\\n' > lib/helper.cpp && printf 'int helper();\\nint main() { return helper(); }\\n' > main.cpp");
        there("git init -q . && git add -A && git -c user.name=t -c user.email=t@t commit -qm one");
        RemoteCMakeBackend::Options options;
        options.folder = project_.path();
        options.host = "Here";
        options.info.system = hostSystem();
        options.info.machine = hostMachine();
        options.info.home = home_.folder();
        options.agent = std::shared_ptr<Agent>(std::shared_ptr<Agent>(), &host_->agent);
        options.work = "proj";
        options.builtinHeaders = CLANG_HEADERS;
        options.inPlace = home_.folder() + "/mine";
        options.settled = [this](const std::atomic<bool>& cancel, std::string& error) { return gate_.wait(cancel, error); };
        session_.setFolder(project_.path(), std::make_shared<RemoteCMakeBackend>(options));
        ASSERT_TRUE(session_.select("linux"));
    }
    std::string there(const std::string& script) { return wsl("mkdir -p " + home_.folder() + "/mine && cd " + home_.folder() + "/mine && " + script); }

    SaveGate gate_;
};

TEST_F(RemoteBuildInPlace, TheUsersOwnFolderIsBuiltOnceTheSavesAreThere) {
    gate_.begin();
    std::string error;
    ASSERT_TRUE(session_.start(build::Action::Build, "all", error)) << error;
    EXPECT_FALSE(session_.waitIdle(std::chrono::milliseconds(500))) << "a save is still on its way";
    EXPECT_EQ(there("ls"), "CMakeLists.txt\nCMakePresets.json\nlib\nmain.cpp");
    gate_.end("");
    ASSERT_TRUE(session_.waitIdle(std::chrono::seconds(90)));
    EXPECT_FALSE(session_.status().succeeded);
    std::vector<build::Diagnostic> problems = session_.diagnostics();
    problems.erase(std::remove_if(problems.begin(), problems.end(), [](const build::Diagnostic& d) { return d.severity != build::Severity::Error; }), problems.end());
    ASSERT_EQ(problems.size(), 1u) << outputOf(session_);
    EXPECT_EQ(problems[0].file, project_.path() / "lib" / "helper.cpp");

    there("printf 'int helper() { return 7; }\\n' > lib/helper.cpp");
    EXPECT_TRUE(run(build::Action::Build).succeeded) << outputOf(session_);
    EXPECT_EQ(there("out/linux/tiny; echo $?"), "7");
    EXPECT_EQ(wsl("ls -A " + home_.folder() + "/.codetools"), "agent") << "nothing is pushed";
    EXPECT_EQ(there("git status --porcelain"), " M lib/helper.cpp") << "git doesn't see the build folder";
    const std::vector<build::TargetInfo> targets = session_.targets();
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets[0].artifact, home_.folder() + "/mine/out/linux/tiny");
    EXPECT_TRUE(run(build::Action::Clean).succeeded);

    // Not everything could be sent: nothing is built.
    gate_.begin();
    gate_.end("main.cpp was changed here and on Here");
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    EXPECT_NE(outputOf(session_).find("main.cpp was changed here and on Here"), std::string::npos) << outputOf(session_);
    EXPECT_EQ(there("ls out/linux/tiny 2>/dev/null || echo none"), "none");

    // Cancelled while it waits.
    gate_.begin();
    ASSERT_TRUE(session_.start(build::Action::Build, "all", error)) << error;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    session_.cancel();
    EXPECT_TRUE(session_.waitIdle(std::chrono::seconds(10)));
    EXPECT_TRUE(session_.status().cancelled);
}

TEST_F(RemoteBuildInPlace, NothingIsBuiltOutsideTheFolder) {
    ASSERT_TRUE(session_.select("home"));
    EXPECT_FALSE(run(build::Action::Configure).succeeded);
    EXPECT_NE(outputOf(session_).find("codetools builds only inside " + home_.folder() + "/mine"), std::string::npos) << outputOf(session_);
    // A link leads out, or nowhere.
    ASSERT_TRUE(session_.select("linux"));
    for (const char* to : {"../elsewhere", "../nowhere"}) {
        there("mkdir -p ../elsewhere && rm -rf out && ln -s " + std::string(to) + " out");
        EXPECT_FALSE(run(build::Action::Configure).succeeded) << to;
        EXPECT_NE(outputOf(session_).find("a link in "), std::string::npos) << outputOf(session_);
    }
    EXPECT_EQ(there("ls -A ../elsewhere; ls -d ../nowhere 2>/dev/null || echo none"), "none");
    // git's own folder.
    for (const char* inside : {".git/b", ".codetools/b", "."}) {
        there("rm -f out");
        project_.write("CMakePresets.json", std::string("{\"version\": 3, \"configurePresets\": [{\"name\": \"linux\", \"generator\": \"Ninja\", \"binaryDir\": \"${sourceDir}/") + inside + "\"}]}");
        EXPECT_FALSE(run(build::Action::Configure).succeeded) << inside;
    }
    EXPECT_EQ(there("ls -d .git/b .codetools CMakeCache.txt 2>/dev/null || echo none"), "none");
}

// F5 on the host: what was built there stops on the line of the file here, with its arguments, folder and variables.
TEST_F(RemoteBuild, WhatWasBuiltThereIsDebuggedFromHere) {
    project_.write("main.cpp", "#include <cstdio>\n#include <cstdlib>\n#include <unistd.h>\nint helper();\nint main(int argc, char** argv) {\n    char folder[1000];\n    int seven = helper();\n"
                               "    std::printf(\"%s|%s|%s|%d|%s\\n\", getcwd(folder, 1000), argv[argc - 1], std::getenv(\"GREETING\"), seven, std::getenv(\"HOME\"));\n    return 3;\n}\n");
    ASSERT_TRUE(run(build::Action::Build).succeeded) << outputOf(session_);
    const std::string source = home_.folder() + "/.codetools/work/proj/src";
    const std::shared_ptr<Agent> agent(std::shared_ptr<Agent>(), &host_->agent);
    const std::atomic<bool> cancel{false};
    std::string error;
    const std::vector<HostTool> tools = toolsOn(agent, cancel, error);
    ASSERT_EQ(error, "");
    dbg::LaunchOptions options;
    options.host = "Here";
    options.exe = fs::u8path(source + "/out/linux/tiny");
    options.args = shellQuote("a 'b' \\ $HOME");
    options.cwd = fs::u8path(source + "/lib");
    options.environment = hostEnvironment(agent, home_.folder(), {{"GREETING", "hi = there"}}, cancel, error);
    ASSERT_EQ(error, "");

    // The unpacked lldb needs its libraries, so it is a script: picked by hand, with a full path.
    const std::string lldb = wsl("printf %s ~/.cache/codetools-tests/lldb/20/usr/lib");
    std::vector<std::string> wanted;
    if (wsl("command -v gdb") != "") {
        wanted.push_back("gdb");
    }
    if (wsl("test -x " + lldb + "/llvm-20/bin/lldb-dap && echo yes") == "yes") {
        const std::string libraries = lldb + "/x86_64-linux-gnu:" + lldb + "/llvm-20/lib";
        const std::string python = lldb + "/python3/dist-packages:" + lldb + "/llvm-20/lib/python3/dist-packages";
        wanted.push_back(home_.folder() + "/lldb-dap");
        wsl("printf '%s\\n' '#!/bin/sh' 'export LD_LIBRARY_PATH=" + libraries + " PYTHONPATH=" + python + "' 'exec " + lldb + "/llvm-20/bin/lldb-dap' > " + wanted.back() + " && chmod +x " + wanted.back());
    }
    if (onMac()) {
        wanted = {""};   // Xcode's, which the agent finds
    }
    if (wanted.empty()) {
        GTEST_SKIP() << "no gdb or lldb in WSL";
    }
    for (const std::string& name : wanted) {
        SCOPED_TRACE(name);
        const std::optional<HostDebugger> debugger = chooseDebugger(tools, name, error);
        ASSERT_TRUE(debugger) << error;
        const std::unique_ptr<dbg::DapSession> session = debugSession(agent, *debugger, {home_.folder(), PathMap(project_.path(), source), {}, {}, {}, nullptr});
        ASSERT_TRUE(session->addBreakpoint(project_.path() / "lib" / "helper.cpp", 1).ok);
        ASSERT_TRUE(session->launch(options).ok);
        dbg::Snapshot s = session->waitForStop();
        ASSERT_EQ(s.state, dbg::SessionState::Paused) << s.error << session->console();
        ASSERT_TRUE(session->resume().ok);
        s = session->waitForStop();
        ASSERT_EQ(s.stop.kind, dbg::StopKind::Breakpoint) << s.error << session->console();
        EXPECT_EQ(s.current.file, project_.path() / "lib" / "helper.cpp");
        EXPECT_EQ(s.current.line, 1u);
        ASSERT_GE(s.stack.size(), 2u);
        EXPECT_EQ(s.stack[1].where.file, project_.path() / "main.cpp");
        ASSERT_TRUE(session->resume().ok);
        s = session->waitForStop();
        EXPECT_EQ(s.state, dbg::SessionState::Exited);
        EXPECT_EQ(s.exitCode.value_or(0), 3u);
        EXPECT_NE(session->console().find(source + "/lib|a 'b' \\ $HOME|hi = there|7|" + home_.folder()), std::string::npos) << session->console();
    }
}

TEST_F(RemoteBuild, WithoutCMakeItSaysWhereItLookedAndWhatToDo) {
    wsl("cd " + home_.folder() + " && mkdir bin && ln -s /bin/sh bin/sh && echo 'PATH=" + home_.folder() + "/bin' > .profile && cp .profile .zprofile");
    host_ = std::make_unique<Connected>(wslHost(), home_.folder());
    ASSERT_TRUE(host_->started()) << host_->problem;
    use();
    EXPECT_FALSE(run(build::Action::Build).succeeded);
    EXPECT_NE(outputOf(session_).find("Tool folders on hosts, then connect again. Looked in " + home_.folder() + "/bin"), std::string::npos) << outputOf(session_);
}

TEST(HostDebuggers, ToolFoldersAreFullPathsOfThatHost) {
    std::vector<std::string> problems;
    const std::string setting = "Mac = /opt/homebrew/bin: /usr/local/bin ; dev box=/opt/my tools/bin:~/bin:bin:";
    EXPECT_EQ(toolFolders(setting, "mac", problems), (std::vector<std::string>{"/opt/homebrew/bin", "/usr/local/bin"}));
    EXPECT_TRUE(problems.empty());
    EXPECT_EQ(toolFolders(setting, "Dev box", problems), (std::vector<std::string>{"/opt/my tools/bin"}));
    EXPECT_EQ(problems.size(), 2u);
    EXPECT_TRUE(toolFolders(setting, "other", problems).empty());
    EXPECT_TRUE(toolFolders("", "Mac", problems).empty());
}

TEST(HostDebuggers, TheBestOneOrTheUsersOwn) {
    using Adapter = dbg::DapSession::Adapter;
    const HostTool gdb{"gdb", "/usr/bin/gdb", "GNU gdb (Ubuntu 15.1-1ubuntu1~24.04.1) 15.1"};
    const HostTool fedora{"gdb", "/usr/bin/gdb", "GNU gdb (Fedora Linux) 16.2-1.fc41"};
    const HostTool gdb12{"gdb", "/usr/bin/gdb", "GNU gdb (Ubuntu 12.1-0ubuntu1~22.04) 12.1"};
    const HostTool lldb18{"lldb-dap", "/usr/bin/lldb-dap", "Ubuntu LLVM version 18.1.3"};
    const HostTool lldb20{"lldb-dap-20", "/usr/bin/lldb-dap-20", "Ubuntu LLVM version 20.1.2"};
    const HostTool lldb23{"lldb-dap", "/opt/lldb-dap", "LLVM version 23.1.8"};
    const HostTool other{"cmake", "/usr/bin/cmake", "cmake version 99.0"};
    std::string error;
    const auto program = [&error](const std::vector<HostTool>& tools, const std::string& wanted = {}) {
        error.clear();
        const std::optional<HostDebugger> found = chooseDebugger(tools, wanted, error);
        return found ? (found->adapter == Adapter::Gdb ? "gdb " : "lldb ") + found->program : std::string();
    };
    EXPECT_EQ(program({other, gdb, lldb20}), "lldb /usr/bin/lldb-dap-20");
    EXPECT_EQ(program({lldb20, lldb23}), "lldb /opt/lldb-dap");
    EXPECT_EQ(program({{"lldb-dap", "/Xcode.app/lldb-dap", "  LLVM version 21.0.0"}}), "lldb /Xcode.app/lldb-dap");
    EXPECT_TRUE(debugsInTerminal({"Linux"}));
    EXPECT_FALSE(debugsInTerminal({"Darwin"}));
    EXPECT_EQ(program({lldb18, gdb}), "gdb /usr/bin/gdb") << "that lldb-dap is too old";
    EXPECT_EQ(program({lldb18, lldb20}), "lldb /usr/bin/lldb-dap-20");
    EXPECT_EQ(program({fedora}), "gdb /usr/bin/gdb");
    EXPECT_EQ(program({other}), "");
    EXPECT_NE(error.find("install"), std::string::npos) << error;
    EXPECT_EQ(program({lldb18, gdb12, {"lldb-dap-21", "/x", ""}}), "");
    EXPECT_NE(error.find("Too old: /usr/bin/lldb-dap (Ubuntu LLVM version 18.1.3), /usr/bin/gdb"), std::string::npos) << error;
    EXPECT_EQ(program({lldb20, gdb}, "gdb"), "gdb /usr/bin/gdb");
    EXPECT_EQ(program({lldb18, gdb}, "lldb"), "lldb /usr/bin/lldb-dap") << "picked by hand";
    EXPECT_EQ(program({}, "/opt/my tools/lldb-dap"), "lldb /opt/my tools/lldb-dap");
    EXPECT_EQ(program({}, "gdb-16"), "gdb gdb-16");
    for (const char* bad : {"bin/gdb", "rm", "/usr/bin/", "/gdb/sh"}) {
        EXPECT_EQ(program({gdb}, bad), "") << bad;
        EXPECT_NE(error.find(bad), std::string::npos) << error;
    }
    const std::string setting = "Dev box = gdb; Ubuntu=/opt/llvm/bin/lldb-dap ;; nonsense";
    EXPECT_EQ(debuggerSetting(setting, "dev box"), "gdb");
    EXPECT_EQ(debuggerSetting(setting, "Ubuntu"), "/opt/llvm/bin/lldb-dap");
    EXPECT_EQ(debuggerSetting(setting, "nonsense"), "");
    EXPECT_EQ(debuggerSetting("", "Ubuntu"), "");
}
