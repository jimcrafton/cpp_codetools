#include "remote/headers.h"

#include "hostfiles.h"
#include "remote/cmakebackend.h"
#include "remote/work.h"

#include <build/presets.h>
#include <mcp/json.h>
#include <paths/paths.h>

#include <algorithm>
#include <sstream>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace remote {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxDepth = 16;
constexpr std::size_t kMaxAnswer = 1u << 20;
constexpr std::size_t kTarBlock = 512;

// Before either script: which files are headers. C++'s own have no extension, and a build folder has programs without one (see copy()).
#define CODETOOLS_FIND "find -L \"$@\" \\( -name CMakeFiles -o -name .git \\) -type d -prune -o -type f -size -8192 " \
                       "\\( -name '*.[hH]*' -o -name '*.i*' -o -name '*.t*' -o -name '*.c*' -o -name '*.def' -o -name '*.gen' -o -name '*.x' -o ! -name '*.*' \\) "
constexpr const char* kStamp = CODETOOLS_FIND "-exec stat -Lc '%n %s %Y' {} + 2>/dev/null | sort | cksum";
// Links are followed by find, which sees a loop; tar wouldn't.
constexpr const char* kSend = CODETOOLS_FIND "-print0 2>/dev/null | tar --format=ustar --null -T - -chf - 2>/dev/null";
#undef CODETOOLS_FIND

bool startsWith(const std::string& text, const std::string& start) {
    return text.compare(0, start.size(), start) == 0;
}

bool endsWith(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

bool isIn(const std::string& path, const std::string& folder) {
    return path == folder || startsWith(path, folder + "/");
}

std::string textOf(const json5::value& value) {
    return value.is_string() ? std::string(value.get_c_str("")) : std::string();
}

// As sh reads it: what CMake writes as "command".
std::vector<std::string> splitCommand(const std::string& text) {
    std::vector<std::string> out;
    std::string word;
    bool any = false;
    char quote = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        const bool more = i + 1 < text.size();
        if (quote == '\'') {
            if (c == '\'') {
                quote = 0;
            } else {
                word += c;
            }
        } else if (c == '\\' && more && (quote == 0 || std::string("$`\"\\").find(text[i + 1]) != std::string::npos)) {
            word += text[++i];
            any = true;
        } else if (c == '"') {
            quote = quote == 0 ? '"' : 0;
            any = true;
        } else if (quote != 0) {
            word += c;
        } else if (c == '\'') {
            quote = c;
            any = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (any) {
                out.push_back(std::move(word));
            }
            word.clear();
            any = false;
        } else {
            word += c;
            any = true;
        }
    }
    if (any) {
        out.push_back(std::move(word));
    }
    return out;
}

std::string absolute(const std::string& path, const std::string& directory) {
    return build::normalPosixPath(!path.empty() && path[0] == '/' ? path : directory + "/" + path);
}

// Without what clang's driver passes on ("-Xclang -include -Xclang file"): the words themselves are read like the rest.
std::vector<std::string> plainArgs(const HostCommand& command) {
    std::vector<std::string> out;
    for (const std::string& arg : command.args) {
        if (arg != "-Xclang") {
            out.push_back(arg);
        }
    }
    static const std::set<std::string> launchers{"ccache", "sccache", "distcc", "icecc"};
    if (out.size() > 1 && launchers.count(out[0].substr(out[0].rfind('/') + 1)) != 0) {
        out.erase(out.begin());
    }
    return out;
}

// Flags that take the next word, whatever it looks like.
bool takesNext(const std::string& arg) {
    static const std::set<std::string> flags{"-o", "-MF", "-MT", "-MQ", "-include-pch", "-arch", "-target", "-Xlinker", "-Xassembler", "-Xpreprocessor", "-x", "-D", "-U", "-I", "-isystem", "-iquote",
                                             "-idirafter", "-include", "-imacros", "-isysroot", "--sysroot", "--param", "-aux-info", "-dumpbase", "-L", "-l", "-T", "-u", "-z"};
    return flags.count(arg) != 0;
}

// Changes how code is read, and clang knows it.
bool keptFlag(const std::string& arg) {
    static const std::set<std::string> flags{"-ansi",         "-pthread",       "-fopenmp",           "-fexceptions",     "-fno-exceptions", "-frtti",           "-fno-rtti",      "-fchar8_t",
                                             "-fno-char8_t",  "-fsigned-char",  "-funsigned-char",    "-fshort-enums",    "-fshort-wchar",   "-fms-extensions",  "-ffreestanding", "-fno-builtin",
                                             "-fPIC",         "-fpic",          "-fPIE",              "-fpie",            "-ffast-math",     "-fno-gnu-keywords", "-pedantic",      "-w",
                                             "-m32",          "-m64",           "-mx32",              "-maes",            "-mpclmul",        "-mpopcnt",         "-mfma",          "-mf16c",
                                             "-mbmi",         "-mbmi2",         "-mlzcnt",            "-msha"};
    if (flags.count(arg) != 0 || startsWith(arg, "-std=")) {
        return true;
    }
    for (const char* start : {"-msse", "-mavx", "-mno-sse", "-mno-avx", "-march=", "-mcpu=", "-mfpu=", "-mfloat-abi="}) {
        if (startsWith(arg, start)) {
            return !endsWith(arg, "=native");   // that is the host's processor, not this one
        }
    }
    // -Werror: clang warns of other things than the host's compiler does, and those aren't errors there.
    return startsWith(arg, "-W") && !startsWith(arg, "-Wl,") && !startsWith(arg, "-Wa,") && !startsWith(arg, "-Wp,") && !startsWith(arg, "-Werror") && arg != "-Winvalid-pch";
}

std::string standardOf(const std::string& language, const std::string& number) {
    static const std::map<std::string, std::string> cxx{{"199711L", "gnu++98"}, {"201103L", "gnu++11"}, {"201402L", "gnu++14"}, {"201703L", "gnu++17"}, {"202002L", "gnu++20"}, {"202302L", "gnu++23"}};
    static const std::map<std::string, std::string> c{{"199901L", "gnu99"}, {"201112L", "gnu11"}, {"201710L", "gnu17"}, {"202311L", "gnu23"}};
    const std::map<std::string, std::string>& known = language == "c" ? c : cxx;
    const auto found = known.find(number);
    return found == known.end() ? std::string() : found->second;
}

std::size_t octal(const char* text, std::size_t size, bool& ok) {
    std::size_t value = 0;
    std::size_t at = 0;
    while (at < size && text[at] == ' ') {
        ++at;
    }
    ok = at < size && text[at] >= '0' && text[at] <= '7';
    for (; at < size && text[at] >= '0' && text[at] <= '7'; ++at) {
        value = value * 8 + static_cast<std::size_t>(text[at] - '0');
    }
    return value;
}

std::string field(const char* text, std::size_t size) {
    std::size_t end = 0;
    while (end < size && text[end] != 0) {
        ++end;
    }
    return std::string(text, end);
}

// A folder with much more than headers below it: "-I/usr" isn't copied.
bool tooWide(const std::string& folder, const std::string& home) {
    static const std::set<std::string> wide{"/usr/lib", "/usr/lib64", "/usr/local", "/usr/share", "/usr/local/lib", "/var/lib"};
    return folder.find('/', 1) == std::string::npos || wide.count(folder) != 0 || isIn(home, folder);
}

std::string lowerCase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
    return text;
}

} // namespace

std::vector<HostCommand> readHostCommands(const std::string& json, std::string& error) {
    mcp::JsonReply reply;
    if (mcp::tooDeep(json, kMaxDepth) || json5::from_string(json, reply.doc()) || !reply.doc().is_array()) {
        error = "its compile_commands.json can't be read";
        return {};
    }
    std::vector<HostCommand> out;
    for (const auto& item : json5::array_view(reply.doc())) {
        HostCommand command;
        command.directory = textOf(mcp::jget(item, "directory"));
        command.file = absolute(textOf(mcp::jget(item, "file")), command.directory);
        const json5::value args = mcp::jget(item, "arguments");
        if (args.is_array()) {
            for (const auto& arg : json5::array_view(args)) {
                command.args.push_back(textOf(arg));
            }
        } else {
            command.args = splitCommand(textOf(mcp::jget(item, "command")));
        }
        if (!command.args.empty()) {
            out.push_back(std::move(command));
        }
    }
    return out;
}

bool HostCompiler::isBuiltin(const std::string& folder) {
    return (folder.find("/gcc/") != std::string::npos || folder.find("/lib/clang/") != std::string::npos) && (endsWith(folder, "/include") || endsWith(folder, "/include-fixed"));
}

const char* HostCompiler::script() {
    return "cd / && printf 'codetools __cplusplus __STDC_VERSION__\\n' | LC_ALL=C \"$@\" -E -v -P - 2>&1";
}

std::optional<HostCompiler> HostCompiler::read(const std::string& text) {
    HostCompiler out;
    std::istringstream lines(text);
    bool listing = false;
    for (std::string line; std::getline(lines, line);) {
        if (startsWith(line, "#include <...>")) {
            listing = true;
        } else if (startsWith(line, "End of search list")) {
            listing = false;
        } else if (listing && startsWith(line, " /") && line.find(" (framework directory)") == std::string::npos) {
            const std::string folder = build::normalPosixPath(line.substr(1));
            if (std::find(out.folders.begin(), out.folders.end(), folder) == out.folders.end()) {
                out.folders.push_back(folder);
            }
        } else if (startsWith(line, "Target: ")) {
            out.target = line.substr(8);
        } else if (startsWith(line, "codetools ")) {
            std::istringstream words(line.substr(10));
            std::string cxx;
            std::string c;
            words >> cxx >> c;
            out.standard = cxx == "__cplusplus" ? standardOf("c", c) : standardOf("c++", cxx);
        }
    }
    const bool plain = !out.target.empty() && std::all_of(out.target.begin(), out.target.end(), nameChar);
    if (out.folders.empty() || !plain) {
        return std::nullopt;
    }
    return out;
}

CompilerQuestion CompilerQuestion::of(const HostCommand& command) {
    const std::vector<std::string> args = plainArgs(command);
    CompilerQuestion out;
    const std::string extension = command.file.substr(command.file.rfind('.') + 1);
    static const std::set<std::string> cxx{"cpp", "cc", "cxx", "c++", "C", "CPP", "cp", "cppm", "ixx", "ccm", "cxxm", "h", "hh", "hpp", "hxx"};
    out.language = extension == "c" ? "c" : cxx.count(extension) != 0 ? "c++" : "";
    if (args.empty() || out.language.empty()) {
        return {};
    }
    out.args.push_back(args[0]);
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "-m32" || arg == "-m64" || arg == "-mx32" || startsWith(arg, "-stdlib=") || startsWith(arg, "--sysroot=") || startsWith(arg, "--target=") || startsWith(arg, "--gcc-toolchain=")) {
            out.args.push_back(arg);
        } else if ((arg == "--sysroot" || arg == "-target" || arg == "-isysroot") && i + 1 < args.size()) {
            out.args.push_back(arg);
            out.args.push_back(args[++i]);
        } else if (arg == "-x" && i + 1 < args.size()) {
            out.language = args[++i].find("c++") != std::string::npos ? "c++" : "c";
        } else if (takesNext(arg)) {
            ++i;
        }
    }
    return out;
}

std::vector<std::string> editorCommand(const HostCommand& command, const HostCompiler& compiler, const std::string& builtin,
                                       const std::function<std::string(const std::string&, bool)>& place) {
    const std::vector<std::string> args = plainArgs(command);
    const bool c = CompilerQuestion::of(command).language == "c";
    std::vector<std::string> out{c ? "clang" : "clang++", "--target=" + compiler.target, "-nostdinc", "-nostdinc++"};
    bool standard = false;
    bool ownFolders = true;
    const auto addFolder = [&](const char* flag, const std::string& folder) {
        const std::string here = place(folder, false);
        if (!here.empty()) {
            out.push_back(flag);
            out.push_back(here);
        }
    };
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        bool done = false;
        for (const char* flag : {"-isystem", "-iquote", "-idirafter", "-include", "-imacros", "-I", "-D", "-U"}) {
            if (!startsWith(arg, flag) || (arg == flag && i + 1 >= args.size())) {
                continue;
            }
            const std::string value = arg == flag ? args[++i] : arg.substr(std::string(flag).size());
            done = true;
            if (flag[1] == 'D' || flag[1] == 'U') {
                out.push_back(flag + value);
            } else if (startsWith(flag, "-i") && (std::string(flag) == "-include" || std::string(flag) == "-imacros")) {
                if (startsWith(arg, "-include-")) {
                    ++i;   // -include-pch: the host's compiler made it
                    break;
                }
                const std::string here = place(absolute(value, command.directory), true);
                if (!here.empty()) {
                    out.push_back(flag);
                    out.push_back(here);
                }
            } else {
                const std::string folder = absolute(value, command.directory);
                // As gcc: naming one of its own folders again doesn't move it to the front.
                if (std::find(compiler.folders.begin(), compiler.folders.end(), folder) == compiler.folders.end()) {
                    addFolder(flag, folder);
                }
            }
            break;
        }
        if (done) {
            continue;
        }
        if (arg == "-nostdinc") {
            ownFolders = false;
        } else if (keptFlag(arg)) {
            standard = standard || startsWith(arg, "-std=") || arg == "-ansi";
            out.push_back(arg);
        } else if (takesNext(arg)) {
            ++i;
        }
    }
    if (ownFolders) {
        bool given = builtin.empty();
        std::vector<std::string> last;
        for (const std::string& folder : compiler.folders) {
            if (!builtin.empty() && HostCompiler::isBuiltin(folder)) {
                if (!given) {
                    out.push_back("-isystem");
                    out.push_back(builtin);
                    given = true;
                }
                last.push_back(folder);   // omp.h, quadmath.h: clang has none of its own
            } else {
                addFolder("-isystem", folder);
            }
        }
        for (const std::string& folder : last) {
            addFolder("-idirafter", folder);
        }
    }
    if (!standard && !compiler.standard.empty()) {
        out.push_back("-std=" + compiler.standard);
    }
    out.push_back("-Wno-unknown-warning-option");   // the ones only gcc has
    return out;
}

bool readTar(const std::string& tar, const std::function<bool(const std::string&, const char*, std::size_t)>& file) {
    std::unordered_map<std::string, std::pair<std::size_t, std::size_t>> seen;   // for a second name of the same file, which comes without its bytes
    const auto rooted = [](std::string name) { return !name.empty() && name[0] == '/' ? name : "/" + name; };
    for (std::size_t at = 0; at + kTarBlock <= tar.size();) {
        const char* header = tar.data() + at;
        at += kTarBlock;
        if (header[0] == 0) {
            return true;   // the end is a block of zeros
        }
        bool ok = false;
        const std::size_t size = octal(header + 124, 12, ok);
        if (!ok || std::string(header + 257, 5) != "ustar" || size > tar.size() - at) {
            return false;
        }
        const std::string prefix = field(header + 345, 155);
        const std::string name = rooted((prefix.empty() ? "" : prefix + "/") + field(header, 100));
        const char type = header[156];
        if (type == '0' || type == 0) {
            seen[name] = {at, size};
            if (!file(name, tar.data() + at, size)) {
                return true;
            }
        } else if (type == '1') {
            const auto first = seen.find(rooted(field(header + 157, 100)));
            if (first != seen.end() && !file(name, tar.data() + first->second.first, first->second.second)) {
                return true;
            }
        }
        at += (size + kTarBlock - 1) / kTarBlock * kTarBlock;
    }
    return false;
}

bool HostHeaders::folderIsInside(const fs::path& folder) {
    const auto known = inside_.find(folder.wstring());
    if (known != inside_.end()) {
        return known->second;
    }
    // A cloned repository could bring a link that leads elsewhere.
    bool inside = paths::isUnder(paths::CheckedPath::check(folder.wstring()), paths::CheckedPath::check(options_.cache.wstring()));
    if (inside) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        inside = !ec;
    }
    inside_[folder.wstring()] = inside;
    return inside;
}

bool HostHeaders::copy(const Group& group, const std::atomic<bool>& cancel, const std::function<void(const std::string&)>& say, Result& result) {
    std::vector<std::string> args{"sh", "-c", kStamp, "sh"};
    args.insert(args.end(), group.roots.begin(), group.roots.end());
    const HostOutput stamp = runOnHost(options_.agent, args, options_.home, cancel, kMaxAnswer);
    if (!stamp.ok()) {
        result.problem = "its headers can't be listed: " + (stamp.problem.empty() ? stamp.err : stamp.problem);
        return false;
    }
    if (endsWith(stamp.out, " 0\n")) {
        return true;   // no such folder, or nothing in it
    }
    std::string title = "1 " + stamp.out.substr(0, stamp.out.find('\n'));
    for (const std::string& root : group.roots) {
        title += " " + root;
    }
    std::vector<std::string> before;
    {
        std::istringstream lines(readFile(group.list));
        std::string line;
        std::getline(lines, line);
        if (line == title) {
            return true;
        }
        while (std::getline(lines, line)) {
            before.push_back(line);
        }
    }
    if (!group.ours) {
        say("copying the headers in " + group.roots.front());
    }
    args[2] = kSend;
    const HostOutput sent = runOnHost(options_.agent, args, options_.home, cancel, kMaxFolder);
    if (!sent.problem.empty()) {
        result.problem = "the headers in " + group.roots.front() + " can't be copied: " + sent.problem;
        return false;
    }
    // Names that differ only in capitals are one file here: the one in small letters stays.
    std::unordered_map<std::string, bool> names;   // in small letters -> it was written so
    std::string list = title + "\n";
    std::unordered_set<std::string> now;
    bool all = true;
    const std::string local = options_.map.local().generic_u8string();
    const bool whole = readTar(sent.out, [&](const std::string& path, const char* bytes, std::size_t size) {
        const std::string normal = build::normalPosixPath(path);
        const bool asked = std::any_of(group.roots.begin(), group.roots.end(), [&normal](const std::string& root) { return isIn(normal, root); });
        const fs::path to = asked ? group.place(normal) : fs::path();
        if (to.empty() || normal.find('\n') != std::string::npos || (size > 4 && std::string(bytes, 4) == "\x7f" "ELF")) {
            return !cancel;
        }
        const std::string lower = lowerCase(normal);
        const auto [same, first] = names.emplace(lower, lower == normal);
        if (!first && (same->second || lower != normal)) {
            return !cancel;
        }
        same->second = lower == normal;
        bool written = false;
        std::string text(bytes, size);
        if (group.ours) {
            text = replaceFolder(text, options_.map.remote(), local);
        }
        if (!folderIsInside(to.parent_path()) || !writeCopy(to, text, written)) {
            all = false;   // open in some program: again the next time
        }
        result.copied += written ? 1 : 0;
        list += normal + "\n";
        now.insert(lower);
        return !cancel;
    });
    if (!whole || cancel) {
        result.problem = "the headers in " + group.roots.front() + " didn't come completely";
        return false;
    }
    for (const std::string& path : before) {
        const fs::path old = now.count(lowerCase(path)) == 0 ? group.place(path) : fs::path();
        std::error_code ec;
        if (!old.empty() && folderIsInside(old.parent_path()) && fs::remove(old, ec)) {
            result.changed = true;
        }
    }
    result.changed = result.changed || result.copied != 0;
    if (all && folderIsInside(group.list.parent_path())) {
        writeFile(group.list, list);
    }
    return true;
}

HostHeaders::Result HostHeaders::update(const std::string& buildFolder, const fs::path& here, const std::string& commands, const std::atomic<bool>& cancel,
                                        const std::function<void(const std::string&)>& say) {
    Result result;
    inside_.clear();
    const fs::path files = options_.cache / "files";
    const fs::path generated = here / "generated";
    for (const fs::path& folder : {here, files, generated}) {
        if (!folderIsInside(folder)) {
            result.problem = folder.u8string() + " leads out of the project";
            return result;
        }
    }
    const std::vector<HostCommand> all = readHostCommands(commands, result.problem);
    if (all.empty()) {
        return result;
    }
    const auto inBuild = [&](const std::string& path) {
        return HostOutputParser::copyOf(generated, path == buildFolder ? "/" : path.substr(buildFolder.size()));
    };
    std::set<std::string> outside;
    std::set<std::string> built;
    std::string leftOut;
    const auto place = [&](const std::string& path, bool file) -> std::string {
        const fs::path local = options_.map.toLocal(path);
        std::error_code ec;
        if (isIn(path, buildFolder) && (local.empty() || buildFolder != options_.map.remote() || !fs::exists(local, ec))) {
            built.insert(path);
            return inBuild(path).generic_u8string();
        }
        if (!local.empty()) {
            return local.generic_u8string();
        }
        if (!file && tooWide(path, options_.home)) {
            leftOut = path;
            return {};
        }
        const fs::path copy = HostOutputParser::copyOf(files, path);
        if (!copy.empty()) {
            outside.insert(path);
        }
        return copy.generic_u8string();
    };
    std::error_code ec;
    const std::string builtin = fs::exists(options_.builtin / "stddef.h", ec) ? options_.builtin.generic_u8string() : std::string();
    std::map<CompilerQuestion, std::optional<HostCompiler>> compilers;
    std::string json = "[";
    std::string silent;
    for (const HostCommand& command : all) {
        const fs::path source = options_.map.toLocal(command.file);
        const CompilerQuestion question = CompilerQuestion::of(command);
        if (question.args.empty() || source.empty() || (isIn(command.file, buildFolder) && !fs::exists(source, ec))) {
            continue;   // moc_window.cpp: no file here
        }
        auto known = compilers.find(question);
        if (known == compilers.end()) {
            if (cancel || compilers.size() >= kMaxCompilers) {
                continue;
            }
            std::vector<std::string> args{"sh", "-c", HostCompiler::script(), "sh"};
            args.insert(args.end(), question.args.begin(), question.args.end());
            args.insert(args.end(), {"-x", question.language});
            const HostOutput answer = runOnHost(options_.agent, args, options_.home, cancel, kMaxAnswer);
            known = compilers.emplace(question, answer.problem.empty() ? HostCompiler::read(answer.out) : std::nullopt).first;
        }
        if (!known->second) {
            silent = question.args[0];
            continue;
        }
        result.target = known->second->target;
        json += json.size() == 1 ? "\n" : ",\n";
        json += "{\"directory\":" + mcp::jsonQuote(options_.map.local().generic_u8string()) + ",\"file\":" + mcp::jsonQuote(source.generic_u8string()) + ",\"arguments\":[";
        const std::vector<std::string> args = editorCommand(command, *known->second, builtin, place);
        for (std::size_t i = 0; i < args.size(); ++i) {
            json += (i == 0 ? "" : ",") + mcp::jsonQuote(args[i]);
        }
        json += "," + mcp::jsonQuote(source.generic_u8string()) + "]}";
    }
    json += "\n]\n";
    if (cancel) {
        return result;
    }
    if (result.target.empty()) {
        result.problem = silent.empty() ? "no C or C++ file of the project is compiled there" : silent + " doesn't say where its headers are";
        return result;
    }
    for (const std::string& root : outside) {
        const bool covered = std::any_of(outside.begin(), outside.end(), [&root](const std::string& other) { return other != root && isIn(root, other); });
        if (covered) {
            continue;
        }
        Group group;
        group.roots = {root};
        group.list = files / ".codetools" / (nameFrom(root) + ".txt");
        group.place = [&files](const std::string& path) { return HostOutputParser::copyOf(files, path); };
        if (!copy(group, cancel, say, result)) {
            return result;
        }
    }
    if (!built.empty()) {
        Group group;
        group.roots.assign(built.begin(), built.end());
        group.list = generated / ".codetools" / "list.txt";
        group.place = inBuild;
        group.ours = true;
        if (!copy(group, cancel, say, result)) {
            return result;
        }
    }
    if (!leftOut.empty()) {
        say("headers in " + leftOut + " aren't copied: too much else is below that folder");
    }
    const fs::path database = here / "compile_commands.json";
    if (readFile(database) != json) {
        const fs::path fresh = here / "compile_commands.new";
        if (writeFile(fresh, json)) {
            fs::rename(fresh, database, ec);
        }
        if (readFile(database) != json) {
            result.problem = database.u8string() + " can't be written";
            return result;
        }
        result.changed = true;
    }
    result.ready = true;
    return result;
}

} // namespace remote
