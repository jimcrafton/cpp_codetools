// What the editors here need to read Linux code (docs/remote-host-plan.md, RH-5): copies of the headers a host's compilers use, and the build's
// compile commands turned into ones that name those copies. The host isn't trusted: only flags known here are kept, every path is one in the
// project or the cache, and nothing is written outside the cache.
#pragma once

#include "remote/agent.h"
#include "remote/process.h"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace remote {

struct HostCommand {
    std::string directory;           // there
    std::string file;                // there, absolute
    std::vector<std::string> args;   // the compiler first
};
// A compile_commands.json's. Nothing, with `error`, when it can't be read.
std::vector<HostCommand> readHostCommands(const std::string& json, std::string& error);

// What a compiler says of itself.
struct HostCompiler {
    std::vector<std::string> folders;   // where it looks for <...>, in order
    std::string target;                 // "x86_64-linux-gnu"
    std::string standard;               // of its own accord: "gnu++17"

    // "/usr/lib/gcc/x86_64-linux-gnu/13/include": its own stddef.h and intrinsics, which only it can read.
    static bool isBuiltin(const std::string& folder);
    // text: what script() wrote.
    static std::optional<HostCompiler> read(const std::string& text);
    // For sh -c, with the compiler, its flags and "c" or "c++" last as its arguments.
    static const char* script();
};

// How to ask for the compiler of one command. Empty args: it isn't C or C++.
struct CompilerQuestion {
    std::vector<std::string> args;   // the compiler and the flags that change its answer
    std::string language;            // "c" or "c++"

    static CompilerQuestion of(const HostCommand& command);
    bool operator<(const CompilerQuestion& other) const { return language != other.language ? language < other.language : args < other.args; }
};

// place: a folder (or, with true, a file) of the host as it is named here; empty: leave it out. builtin: clang's own headers here; empty: the host
// compiler's are used, with errors in its intrinsics. The first one is "clang++" or "clang".
std::vector<std::string> editorCommand(const HostCommand& command, const HostCompiler& compiler, const std::string& builtin,
                                       const std::function<std::string(const std::string& path, bool file)>& place);

// Each file in a tar (ustar) stream; `file` returns false to end it. False: it was cut short or isn't one.
bool readTar(const std::string& tar, const std::function<bool(const std::string& path, const char* bytes, std::size_t size)>& file);

class HostHeaders {
public:
    static constexpr std::size_t kMaxFolder = 512u << 20;    // bytes of one folder's headers
    static constexpr std::size_t kMaxCompilers = 32;         // asked, in one project
    static constexpr const char* kCommands = "compile_commands.host.json";   // as the host has them

    struct Options {
        std::shared_ptr<Agent> agent;
        std::string home;                // there
        PathMap map;                     // the project
        std::filesystem::path cache;     // here: .codetools/remote/<host>
        std::filesystem::path builtin;   // clang's own headers; may be missing
    };
    struct Result {
        bool ready = false;     // `here` has a compile_commands.json for the editors
        bool changed = false;   // it, or a header, isn't what it was
        std::size_t copied = 0;
        std::string target;
        std::string problem;    // for the user
    };

    explicit HostHeaders(Options options) : options_(std::move(options)) {}

    // Copies what is new and writes here/compile_commands.json from here/kCommands. buildFolder: there; here: its folder in the cache. Blocking.
    Result update(const std::string& buildFolder, const std::filesystem::path& here, const std::string& commands, const std::atomic<bool>& cancel,
                  const std::function<void(const std::string&)>& say);

private:
    // Folders and files of the host that are copied and checked together.
    struct Group {
        std::vector<std::string> roots;
        std::filesystem::path list;   // what was copied of them, and when
        std::function<std::filesystem::path(const std::string&)> place;
        bool ours = false;            // files of the build: they name the project's folder there
    };
    bool copy(const Group& group, const std::atomic<bool>& cancel, const std::function<void(const std::string&)>& say, Result& result);
    bool folderIsInside(const std::filesystem::path& folder);

    const Options options_;
    std::map<std::wstring, bool> inside_;   // folderIsInside(), during one update
};

} // namespace remote
