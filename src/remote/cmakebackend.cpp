#include "remote/cmakebackend.h"

#include "hostfiles.h"
#include "remote/headers.h"
#include "remote/work.h"

#include <build/cmakebackend.h>
#include <cmakemodel/fileapi.h>
#include <paths/paths.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <regex>
#include <sstream>
#include <system_error>

namespace remote {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxErrorText = 4096;
constexpr std::size_t kMaxSmall = 64u * 1024u;
constexpr std::size_t kMaxShownPath = 600;
constexpr std::size_t kMaxCores = 256;
constexpr int kPollMs = 100;

const std::atomic<bool> kNever{false};

class HostRunner : public build::Runner {
public:
    HostRunner(std::shared_ptr<Agent> agent, std::string cwd) : agent_(std::move(agent)), cwd_(std::move(cwd)) {}

    bool start(const build::ProcessOptions& options, build::LineHandler onLine, ExitHandler onExit, std::string& error) override {
        HostProcessOptions there;
        there.args = options.args;
        there.cwd = cwd_;
        there.env = {{"LC_MESSAGES", "C"}, {"LANGUAGE", "C"}};   // English messages, which the problem parser reads
        return process_.start(agent_, there, std::move(onLine), std::move(onExit), error);
    }
    void kill() override { process_.kill(); }
    void wait() override { process_.wait(); }

private:
    std::shared_ptr<Agent> agent_;
    std::string cwd_;
    HostProcess process_;
};

} // namespace

HostOutput runOnHost(const std::shared_ptr<Agent>& agent, const std::vector<std::string>& args, const std::string& cwd, const std::atomic<bool>& cancel, std::size_t maxBytes) {
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        HostOutput output;
        bool ended = false;
        bool tooMuch = false;
    };
    const auto state = std::make_shared<State>();
    std::string fields = "{\"args\":[";
    for (std::size_t i = 0; i < args.size(); ++i) {
        fields += (i == 0 ? "" : ",") + mcp::jsonQuote(args[i]);
    }
    const std::uint32_t job = agent->open("process", fields + "],\"cwd\":" + mcp::jsonQuote(cwd) + "}", [state, maxBytes](Message& message) {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (message.type == "data") {
            const bool err = message.text("stream") == "err";
            std::string& into = err ? state->output.err : state->output.out;
            if (into.size() + message.data.size() <= (err ? kMaxErrorText : maxBytes)) {
                into += message.data;
            } else {
                state->tooMuch = state->tooMuch || !err;
            }
        } else if (message.type == "end") {
            state->output.problem = message.text("error");
            state->output.code = static_cast<int>(message.field("code").get<double>(-1));
            state->ended = true;
        }
        state->changed.notify_all();
        return true;
    });
    if (job == 0) {
        state->output.problem = "not connected";
        return state->output;
    }
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->ended && !cancel && !state->tooMuch) {
        state->changed.wait_for(lock, std::chrono::milliseconds(kPollMs));
    }
    if (!state->ended) {
        lock.unlock();
        agent->cancel(job);
        lock.lock();
        state->changed.wait(lock, [&state]() { return state->ended; });
        state->output.problem = cancel ? "stopped" : "it wrote too much";
    }
    if (state->tooMuch) {
        state->output.problem = "it wrote too much";
    }
    return state->output;
}

HostOutputParser::HostOutputParser(PathMap map, std::string buildDir, fs::path outside, std::function<void(const std::vector<std::string>&)> fetch)
    : map_(std::move(map)), buildDir_(std::move(buildDir)), outside_(std::move(outside)), fetch_(std::move(fetch)), parser_(map_.local(), {}) {}

fs::path HostOutputParser::copyOf(const fs::path& outside, const std::string& file) {
    fs::path out = outside;
    const std::string path = build::normalPosixPath(file);
    for (std::size_t at = 1; at < path.size();) {
        const std::size_t end = path.find('/', at) == std::string::npos ? path.size() : path.find('/', at);
        const std::string part = path.substr(at, end - at);
        if (!windowsName(part)) {
            return {};
        }
        out /= fs::u8path(part);
        at = end + 1;
    }
    return out;
}

std::optional<std::string> HostOutputParser::shown(const std::string& line) const {
    return replaceFolder(line, map_.remote(), map_.local().generic_u8string());
}

std::vector<build::Diagnostic> HostOutputParser::feed(const std::string& line) {
    // "path:3:7: error: ..." and "path:3: ...". A name relative to where ninja and make run, or one of the host's own files, gets its place here.
    static const std::regex place(R"(^([^\s:][^:]*):(\d+):)");
    // ld: "main.cpp:(.text+0x9): undefined reference to `f()'", with "/usr/bin/ld: " and the object's name before it at times.
    static const std::regex undefined(R"(^(?:.*[\s:])?([^\s:]+):(?:\([^)]*\)|\d+):\s*(undefined reference to .*|multiple definition of .*)$)");
    std::smatch m;
    if (std::regex_match(line, m, undefined)) {
        build::Diagnostic d;
        d.message = m[1].str() + ": " + m[2].str();
        d.tool = "linker";
        std::vector<build::Diagnostic> out = parser_.finish();
        out.push_back(std::move(d));
        return out;
    }
    if (!std::regex_search(line, m, place)) {
        return parser_.feed(*shown(line));
    }
    const std::string name = m[1].str();
    const std::string file = build::normalPosixPath(name[0] == '/' ? name : buildDir_ + "/" + name);
    const std::string rest = *shown(line.substr(name.size()));
    fs::path here = map_.toLocal(file);
    if (here.empty()) {
        here = copyOf(outside_, file);
        if (here.empty()) {
            return parser_.feed(line);
        }
        std::vector<build::Diagnostic> found = parser_.feed(here.generic_u8string() + rest);
        if (!found.empty() && wanted_.size() < RemoteCMakeBackend::kMaxFetchedFiles && std::find(wanted_.begin(), wanted_.end(), file) == wanted_.end()) {
            wanted_.push_back(file);
        }
        return found;
    }
    return parser_.feed(here.generic_u8string() + rest);
}

std::vector<build::Diagnostic> HostOutputParser::finish() {
    if (!wanted_.empty() && fetch_) {
        fetch_(wanted_);
    }
    wanted_.clear();
    return parser_.finish();
}

RemoteCMakeBackend::RemoteCMakeBackend(Options options)
    : options_(std::move(options)),
      root_(options_.inPlace.empty() ? options_.info.home + "/.codetools/work/" + options_.work : options_.inPlace),
      source_(options_.inPlace.empty() ? root_ + "/" + kSourceArea : root_),
      map_(options_.folder, source_),
      cache_(cacheOf(options_.folder, options_.host)) {
    reload();
}

RemoteCMakeBackend::~RemoteCMakeBackend() {
    if (loader_.joinable()) {
        loader_.join();
    }
    ending_ = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        editorWake_.notify_all();
    }
    if (editorWorker_.joinable()) {
        editorWorker_.join();
    }
}

fs::path RemoteCMakeBackend::cacheOf(const fs::path& folder, const std::string& host) {
    return folder / ".codetools" / "remote" / fs::u8path(nameFrom(host));
}

std::unique_ptr<build::Runner> RemoteCMakeBackend::runner() const {
    return std::make_unique<HostRunner>(options_.agent, source_);
}

void RemoteCMakeBackend::reload() {
    const build::PresetHost host{options_.info.system, source_, {{"HOME", options_.info.home}}};
    build::Presets presets = build::loadPresets(options_.folder, &host);
    std::lock_guard<std::mutex> lock(mutex_);
    presets_ = std::move(presets);
    ++version_;
}

std::vector<build::Choice> RemoteCMakeBackend::choices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<build::Choice> out;
    for (const build::BuildChoice& c : presets_.choices()) {
        out.push_back({c.id, c.displayName});
    }
    return out;
}

std::string RemoteCMakeBackend::problem() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!presets_.choices().empty()) {
        return {};
    }
    return presets_.errors.empty() ? "no CMake preset is for " + options_.info.system : presets_.errors.front();
}

build::ConfigurePreset RemoteCMakeBackend::configureOf(const std::string& choice) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::optional<build::BuildChoice> c = presets_.choice(choice);
    const build::ConfigurePreset* preset = c ? presets_.findConfigure(c->configurePreset) : nullptr;
    return preset != nullptr ? *preset : build::ConfigurePreset{};
}

fs::path RemoteCMakeBackend::buildDir(const std::string& choice) const {
    return choice.empty() ? fs::path() : cache_ / fs::u8path(nameFrom(choice));
}

std::string RemoteCMakeBackend::buildFolder(const std::string& choice) const {
    return configureOf(choice).hostBinaryDir;
}

bool RemoteCMakeBackend::mayBuildIn(const std::string& folder) const {
    if (folder.rfind(root_ + "/", 0) != 0) {
        return false;
    }
    const std::string first = folder.substr(root_.size() + 1, folder.find('/', root_.size() + 1) - root_.size() - 1);
    return options_.inPlace.empty() || (first != ".git" && first != ".codetools");
}

bool RemoteCMakeBackend::staysInPlace(const std::string& folder, std::string& error) const {
    const HostOutput real = runOnHost(options_.agent, {"sh", "-c", "p=$1; while ! [ -e \"$p\" ] && ! [ -L \"$p\" ]; do p=${p%/*}; done; cd -- \"$p\" && pwd -P", "sh", folder}, options_.info.home,
                                      cancel_, kMaxSmall);
    const std::string path = real.out.substr(0, real.out.find('\n'));
    if (real.ok() && (path == root_ || path.rfind(root_ + "/", 0) == 0)) {
        return true;
    }
    error = !real.problem.empty() ? options_.host + ": " + real.problem
                                  : "not built: a link in " + folder + " leads to " + (path.empty() ? "nothing" : path) + ", and codetools builds only inside " + root_;
    return false;
}

bool RemoteCMakeBackend::push(const std::function<void(const std::string&)>& say, std::string& error) {
    FileList list = filesOf(options_.folder, options_.git.get(), cancel_, error);
    if (!error.empty()) {
        return false;
    }
    const PushResult pushed = remote::push(*options_.agent, options_.work, kSourceArea, list.files, sums_, cancel_, {});
    if (!pushed.conflicts.empty()) {
        for (const std::string& file : pushed.conflicts) {
            say("changed on " + options_.host + ": " + file);
        }
        const std::size_t n = pushed.conflicts.size();
        error = "nothing was sent or built: " + std::to_string(n) + (n == 1 ? " file was" : " files were") + " changed on " + options_.host + " since the last push, in " + source_ +
                ". Keep what you need of them, delete them there, and build again";
        return false;
    }
    if (!pushed.error.empty()) {
        error = "the project can't be sent to " + options_.host + ": " + pushed.error;
        return false;
    }
    list.notes.insert(list.notes.end(), pushed.notes.begin(), pushed.notes.end());
    for (const std::string& note : list.notes) {
        say(note);
    }
    say("Pushed to " + options_.host + ": " + std::to_string(pushed.sent.size()) + " sent, " + std::to_string(pushed.removed.size()) + " deleted");
    return true;
}

bool RemoteCMakeBackend::prepare(const std::string& choice, build::Environment&, const std::function<void(const std::string&)>& say, std::string& error) {
    cancel_ = false;
    if (!options_.inPlace.empty()) {
        if (options_.settled && !options_.settled(cancel_, error)) {
            return false;
        }
        reload();   // the presets may have come just now
    }
    const std::string folder = buildFolder(choice);
    if (!mayBuildIn(folder)) {
        error = "this preset can't be built on " + options_.host + ": its binaryDir is " + (folder.empty() ? "not set" : folder) + ", and codetools builds only inside " + root_;
        return false;
    }
    if (!options_.inPlace.empty()) {
        if (!staysInPlace(folder, error)) {
            return false;
        }
        say("In " + root_ + " on " + options_.host);
    } else if (!push(say, error)) {
        return false;
    }
    const HostOutput has = runOnHost(options_.agent, {"sh", "-c", "command -v cmake >/dev/null && echo cmake; command -v ninja >/dev/null && echo ninja; getconf _NPROCESSORS_ONLN; printf 'PATH=%s\\n' \"$PATH\""},
                                     options_.info.home, cancel_, kMaxSmall);
    if (!has.problem.empty()) {
        error = options_.host + ": " + has.problem;
        return false;
    }
    if (has.out.find("cmake\n") == std::string::npos) {
        const std::size_t at = has.out.find("PATH=");
        std::string path = at == std::string::npos ? std::string() : has.out.substr(at + 5, has.out.find('\n', at) - at - 5);
        path.erase(std::remove_if(path.begin(), path.end(), [](unsigned char c) { return c < ' ' || c == 0x7f; }), path.end());
        error = "cmake was not found on " + options_.host + ". If it is there, name its folder in Options > Remote Hosts > Tool folders on hosts, then connect again. "
                "Looked in " + (path.size() > kMaxShownPath ? path.substr(0, kMaxShownPath) + "..." : path);
        return false;
    }
    std::istringstream lines(has.out);
    std::size_t cores = 1;
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.size() < 6 && line.find_first_not_of("0123456789") == std::string::npos) {
            cores = static_cast<std::size_t>(std::stoul(line));
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ninja_ = has.out.find("ninja\n") != std::string::npos;
    cores_ = cores == 0 ? 1 : cores > kMaxCores ? kMaxCores : cores;
    return true;
}

bool RemoteCMakeBackend::needsConfigure(const std::string& choice) const {
    const build::ConfigurePreset configure = configureOf(choice);
    // As here (CMakeBackend): the File API's reply and the editor's flags are needed too.
    const HostOutput there = runOnHost(options_.agent, {"sh", "-c", "test -e \"$1/CMakeCache.txt\" && test -d \"$1/.cmake/api/v1/reply\" && { test \"$2\" = no || test -e \"$1/compile_commands.json\"; }",
                                                        "sh", configure.hostBinaryDir, configure.writesCompileCommands() ? "yes" : "no"},
                                       options_.info.home, cancel_, kMaxSmall);
    return !there.ok();
}

std::vector<std::string> RemoteCMakeBackend::configureCommand(const std::string& choice) {
    const build::ConfigurePreset configure = configureOf(choice);
    // A new build folder in the user's own is one that git ignores: else it would be copied here, and show up in git status.
    runOnHost(options_.agent, {"sh", "-c", "[ \"$2\" = no ] || [ -e \"$1\" ] || { mkdir -p \"$1\" && echo '*' > \"$1/.gitignore\"; }; "
                                           "mkdir -p \"$1/.cmake/api/v1/query\" && : > \"$1/.cmake/api/v1/query/codemodel-v2\"",
                               "sh", configure.hostBinaryDir, options_.inPlace.empty() ? "no" : "yes"}, options_.info.home, cancel_, kMaxSmall);
    std::vector<std::string> args{"cmake"};
    if (configure.builtIn) {
        std::lock_guard<std::mutex> lock(mutex_);
        args.insert(args.end(), {"-S", source_, "-B", configure.hostBinaryDir, "-G", ninja_ ? configure.generator : std::string("Unix Makefiles")});
        for (const auto& [name, value] : configure.cacheVariables) {
            args.push_back("-D" + name + "=" + value);
        }
    } else {
        args.insert(args.end(), {"--preset", configure.name});
    }
    if (configure.cacheVariables.count("CMAKE_EXPORT_COMPILE_COMMANDS") == 0) {
        args.push_back("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON");
    }
    return args;
}

bool RemoteCMakeBackend::buildSteps(const std::string& choice, build::Action action, const std::string& target, std::vector<build::BuildStep>& steps, std::string& error) {
    if (action == build::Action::Installer) {
        error = "an installer is made from a build on this computer: pick \"This computer\" in the Build toolbar";
        return false;
    }
    const build::ConfigurePreset configure = configureOf(choice);
    build::BuildStep step;
    step.command = {"cmake", "--build"};
    std::lock_guard<std::mutex> lock(mutex_);
    const std::optional<build::BuildChoice> c = presets_.choice(choice);
    if (c && !c->buildPreset.empty()) {
        step.command.insert(step.command.end(), {"--preset", c->buildPreset});
    } else {
        step.command.push_back(configure.hostBinaryDir);
    }
    if (action == build::Action::Clean) {
        step.command.insert(step.command.end(), {"--target", "clean"});
    } else if (!target.empty()) {
        step.command.insert(step.command.end(), {"--target", target});
    }
    if (action == build::Action::Rebuild) {
        step.command.push_back("--clean-first");
    }
    step.command.insert(step.command.end(), {"--parallel", std::to_string(cores_)});   // make has no default of its own but one
    steps.push_back(std::move(step));
    return true;
}

std::unique_ptr<build::OutputParser> RemoteCMakeBackend::parser(const std::string& choice) const {
    const fs::path outside = cache_ / "files";
    return std::make_unique<HostOutputParser>(map_, buildFolder(choice), outside, [agent = options_.agent, cwd = options_.info.home, outside, inside = isInside(outside)](const std::vector<std::string>& files) {
        if (inside) {
            fetchFiles(agent, cwd, outside, files);
        }
    });
}

void RemoteCMakeBackend::fetchFiles(const std::shared_ptr<Agent>& agent, const std::string& cwd, const fs::path& outside, const std::vector<std::string>& files) {
    for (const std::string& file : files) {
        const fs::path copy = HostOutputParser::copyOf(outside, file);
        const HostOutput got = runOnHost(agent, {"cat", "--", file}, cwd, kNever, kMaxFetched);
        if (copy.empty() || !got.ok() || !paths::isUnder(paths::CheckedPath::check(copy.parent_path().wstring()), paths::CheckedPath::check(outside.wstring()))) {
            continue;
        }
        std::error_code ec;
        fs::create_directories(copy.parent_path(), ec);
        bool written = false;
        writeCopy(copy, got.out, written);
    }
}

bool RemoteCMakeBackend::isInside(const fs::path& folder) const {
    return paths::isUnder(paths::CheckedPath::check(folder.wstring()), paths::CheckedPath::check(options_.folder.wstring()));
}

void RemoteCMakeBackend::fetchReply(const std::string& choice) {
    const std::string folder = buildFolder(choice);
    const fs::path here = buildDir(choice);
    if (!mayBuildIn(folder) || !isInside(here / ".cmake" / "api" / "v1")) {
        return;
    }
    const fs::path api = here / ".cmake" / "api" / "v1";
    // The index's name has the time in it: the same one is the same reply.
    const HostOutput index = runOnHost(options_.agent, {"sh", "-c", "cd \"$1/.cmake/api/v1/reply\" && ls index-*.json | tail -n 1", "sh", folder}, options_.info.home, cancel_, kMaxSmall);
    const std::string name = index.out.substr(0, index.out.find('\n'));
    std::error_code ec;
    if (!index.ok() || !safeName(name) || fs::exists(api / "reply" / fs::u8path(name), ec)) {
        return;
    }
    // "<size> <name>" for each, then all of them one after the other.
    const HostOutput reply = runOnHost(options_.agent, {"sh", "-c", "cd \"$1/.cmake/api/v1/reply\" && wc -c -- *.json && echo = && cat -- *.json", "sh", folder}, options_.info.home, cancel_, kMaxReply);
    const std::size_t split = reply.out.find("\n=\n");
    if (!reply.ok() || split == std::string::npos) {
        return;
    }
    fs::create_directories(api, ec);
    std::ofstream(cache_.parent_path() / ".gitignore", std::ios::binary) << "*\n";
    const fs::path fresh = api / "reply.new";
    fs::remove_all(fresh, ec);
    fs::create_directories(fresh, ec);
    std::istringstream lines(reply.out.substr(0, split));
    std::vector<std::pair<std::size_t, std::string>> files;
    std::size_t total = 0;
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::size_t size = 0;
        std::string file;
        words >> size >> std::ws;
        std::getline(words, file);
        if (file != "total") {
            files.emplace_back(size, file);
            total += size;
        }
    }
    std::size_t at = split + 3;
    if (ec || reply.out.size() - at != total) {
        return;   // one of them changed meanwhile: the next run gets them
    }
    for (const auto& [size, file] : files) {
        if (!windowsName(file) || file.find('/') != std::string::npos || !writeFile(fresh / fs::u8path(file), replaceFolder(reply.out.substr(at, size), source_, options_.folder.generic_u8string()))) {
            return;
        }
        at += size;
    }
    fs::remove_all(api / "reply", ec);
    fs::rename(fresh, api / "reply", ec);
    // As the host has it; HostHeaders makes the editors' of it.
    const HostOutput commands = runOnHost(options_.agent, {"cat", "--", folder + "/compile_commands.json"}, options_.info.home, cancel_, kMaxReply);
    if (commands.ok()) {
        writeFile(here / HostHeaders::kCommands, commands.out);
    }
}

void RemoteCMakeBackend::readCache(const std::string& choice) {
    std::string configuration;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configuration = build::configurationOf(presets_, choice);
    }
    std::vector<build::TargetInfo> targets;
    if (!choice.empty() && isInside(cache_)) {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        const cmakemodel::LoadResult loaded = cmakemodel::loadFileApi(buildDir(choice).u8string(), configuration);
        targets = build::targetsOf(loaded.model, {});
    }
    const std::string folder = buildFolder(choice);
    for (build::TargetInfo& target : targets) {
        if (!target.artifact.empty()) {
            const std::string path = fs::u8path(target.artifact).generic_u8string();
            target.artifact = path[0] == '/' ? path : folder + "/" + path;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (watched_ == choice && targets != targets_) {
        targets_ = std::move(targets);
        ++version_;
    }
}

void RemoteCMakeBackend::watch(const std::string& choice) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (watched_ != choice) {
        watched_ = choice;
        targets_.clear();
        editing_.database.clear();
        ++version_;
    }
}

void RemoteCMakeBackend::refreshTargets() {
    std::string choice;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        choice = watched_;
    }
    if (loader_.joinable()) {
        loader_.join();
    }
    loader_ = std::thread([this, choice]() { readCache(choice); });
    prepareEditing(choice);
}

void RemoteCMakeBackend::readTargetsNow(const std::string& choice) {
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        fetchReply(choice);
    }
    readCache(choice);
    prepareEditing(choice);
}

build::HostEditing RemoteCMakeBackend::editing() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return editing_;
}

void RemoteCMakeBackend::prepareEditing(const std::string& choice) {
    if (options_.info.system != "Linux" || !isInside(cache_)) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (choice.empty() || choice != watched_) {
        return;
    }
    editorWanted_ = choice;
    if (!editorWorker_.joinable()) {
        editorWorker_ = std::thread([this]() { editorMain(); });
    }
    editorWake_.notify_all();
}

void RemoteCMakeBackend::editorMain() {
    HostHeaders headers({options_.agent, options_.info.home, map_, cache_, options_.builtinHeaders});
    while (true) {
        std::string choice;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            editorWake_.wait(lock, [this]() { return ending_ || !editorWanted_.empty(); });
            if (ending_) {
                return;
            }
            choice.swap(editorWanted_);
        }
        const fs::path here = buildDir(choice);
        std::string commands;
        {
            std::lock_guard<std::mutex> lock(cacheMutex_);
            commands = readFile(here / HostHeaders::kCommands);
        }
        const auto show = [this, &choice](const std::function<void(build::HostEditing&)>& change) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (watched_ == choice) {
                change(editing_);
                ++version_;
            }
        };
        if (commands.empty()) {
            show([this](build::HostEditing& editing) {
                editing.note = "the editors keep this computer's compile commands until the project has been configured on " + options_.host;
            });
            continue;
        }
        std::error_code ec;
        if (fs::exists(here / "compile_commands.json", ec)) {   // the last connection's, until it has been looked at
            show([&here](build::HostEditing& editing) { editing.database = here; });
        }
        const HostHeaders::Result result = headers.update(buildFolder(choice), here, commands, ending_, [this, &show](const std::string& line) {
            show([this, &line](build::HostEditing& editing) { editing.note = options_.host + ": " + line; });
        });
        if (ending_) {
            return;
        }
        show([this, &result, &here](build::HostEditing& editing) {
            if (result.ready) {
                editing.database = here;
                editing.revision += result.changed ? 1 : 0;
                editing.note = "the editors read C++ as " + options_.host + " does (" + result.target + ")" +
                               (result.copied == 0 ? std::string() : ", with " + std::to_string(result.copied) + " new or changed headers copied");
            } else {
                editing.note = "the editors can't read C++ as " + options_.host + " does: " + result.problem;
            }
        });
    }
}

std::vector<build::TargetInfo> RemoteCMakeBackend::targets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return targets_;
}

} // namespace remote
