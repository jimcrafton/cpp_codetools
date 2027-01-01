#include <git/client.h>

#include <paths/paths.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <system_error>

namespace git {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxSmallFile = 64 * 1024;   // a .git file, commondir, alternates
constexpr std::size_t kMaxIncludes = 64;
constexpr std::size_t kMaxAlternates = 32;
constexpr std::size_t kMaxStateFile = 1u << 20;

bool isLocal(const fs::path& path) {
    return paths::CheckedPath::check(path.wstring()).isLocal();
}

std::string trimmed(std::string text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.pop_back();
    }
    std::size_t from = 0;
    while (from < text.size() && std::isspace(static_cast<unsigned char>(text[from]))) {
        ++from;
    }
    return text.substr(from);
}

std::string smallFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string text(kMaxSmallFile, '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return text;
}

// `text` as git reads a path in a file: relative to `base`. Text that isn't UTF-8 makes an empty path.
fs::path pathFrom(const std::string& text, const fs::path& base) {
    try {
        const fs::path path = fs::u8path(text);
        const std::string first = text.substr(0, 2);
        if (path.is_absolute() || first == "//" || first == "\\\\") {
            return path;
        }
        return (base / path).lexically_normal();
    } catch (const std::system_error&) {
        return {};
    }
}

std::string shown(const fs::path& path) {
    return path.u8string();
}

bool startsWith(const std::string& text, const char* start) {
    return text.rfind(start, 0) == 0;
}

// Keys whose values are addresses, which nothing here goes to by itself.
bool isAddressKey(const std::string& key) {
    return startsWith(key, "remote.") || startsWith(key, "branch.") || startsWith(key, "url.") || startsWith(key, "submodule.") ||
           startsWith(key, "http.") || startsWith(key, "https.") || startsWith(key, "credential.") || startsWith(key, "lfs.");
}

// Keys whose values git reads as a path, relative ones too.
bool isPathKey(const std::string& key) {
    static const char* const keys[] = {"core.worktree",      "core.attributesfile", "core.excludesfile",
                                       "core.hookspath",     "commit.template",     "mailmap.file",
                                       "blame.ignorerevsfile", "diff.orderfile",    "include.path"};
    const auto isIt = [&key](const char* name) { return key == name; };
    return std::any_of(std::begin(keys), std::end(keys), isIt) ||
           (startsWith(key, "includeif.") && key.size() > 5 && key.compare(key.size() - 5, 5, ".path") == 0);
}

bool isInclude(const std::string& key) {
    return key == "include.path" || (startsWith(key, "includeif.") && isPathKey(key));
}

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Another repository's, set in the shell the IDE was started from.
const std::vector<std::string> kRepositoryVariables = {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR", "GIT_OBJECT_DIRECTORY",
                                                       "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_NAMESPACE", "GIT_PREFIX", "GIT_CEILING_DIRECTORIES"};

void dropRepositoryVariables(build::Environment& env) {
    for (const std::string& name : kRepositoryVariables) {
        env.erase(name);
    }
}

// What query() takes away and sets besides, here and on a host.
const std::vector<std::string> kProgramVariables = {"GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT", "GIT_EXTERNAL_DIFF", "GIT_ASKPASS", "SSH_ASKPASS"};
const std::vector<std::pair<std::string, std::string>> kQueryVariables = {
    {"GIT_OPTIONAL_LOCKS", "0"},      // status doesn't write the index, so watching .git doesn't see it
    {"GIT_NO_LAZY_FETCH", "1"},       // a partial clone's missing objects stay missing
    {"GIT_ALLOW_PROTOCOL", "none"},   // the same for a git that doesn't know that one
    {"GIT_LFS_SKIP_SMUDGE", "1"},
    {"GIT_TERMINAL_PROMPT", "0"}};
const std::vector<std::pair<std::string, std::string>> kActVariables = {
    {"GIT_TERMINAL_PROMPT", "0"},
    {"GIT_MERGE_AUTOEDIT", "no"},
    {"GIT_EDITOR", "true"}};   // there is nowhere to show one
// Not detached: what git leaves running ends with it, in the middle of its work.
const std::vector<std::string> kActArguments = {"--no-pager", "-c", "color.ui=false", "-c", "gc.autoDetach=false", "-c", "maintenance.autoDetach=false"};

// For query(), with the folder hooks are looked for in.
std::vector<std::string> safeArguments(const std::string& noHooks, const std::vector<std::string>& filters) {
    std::vector<std::string> args = {"--no-pager"};
    const auto set = [&args](const std::string& setting) {
        args.push_back("-c");
        args.push_back(setting);
    };
    set("core.fsmonitor=false");
    set("core.hooksPath=" + noHooks);
    set("core.sshCommand=");
    set("credential.helper=");
    set("diff.external=");
    set("core.pager=cat");
    set("color.ui=false");
    set("log.showSignature=false");   // runs gpg.program
    set("core.quotePath=false");
    // Status and diff run a file's clean filter to compare it, not only cat-file --filters its smudge.
    for (const std::string& name : filters) {
        for (const char* what : {"clean", "smudge", "process"}) {
            set("filter." + name + "." + what + "=");
        }
        set("filter." + name + ".required=false");
    }
    return args;
}

constexpr const char* kNoHooksThere = "/dev/null";

Runner::Call callThere(const std::string& folder, std::vector<std::string> args, bool query) {
    Runner::Call call;
    call.args = std::move(args);
    call.cwd = folder;
    call.maxOutput = Client::kMaxOutput;
    call.unset = kRepositoryVariables;
    call.env = query ? kQueryVariables : kActVariables;
    if (query) {
        call.unset.insert(call.unset.end(), kProgramVariables.begin(), kProgramVariables.end());
    }
    return call;
}

// filter.<name>.clean and the like, when it names a program.
void addFilter(const std::string& key, const std::string& value, std::set<std::string>& filters) {
    const std::string name = lowered(key);
    if (startsWith(name, "filter.")) {
        const std::size_t dot = key.rfind('.');
        const std::string what = name.substr(dot + 1);
        if (dot > 7 && !value.empty() && (what == "clean" || what == "smudge" || what == "process")) {
            filters.insert(key.substr(7, dot - 7));
        }
    }
}

void reportFilters(const std::set<std::string>& filters, ConfigReport& report) {
    for (const std::string& name : filters) {
        // -c takes the key up to the first '=': such a filter couldn't be turned off.
        if (name.find('=') != std::string::npos || name.find('\n') != std::string::npos) {
            report.problem = "its config has a filter with an odd name: " + name;
            return;
        }
        report.filters.push_back(name);
    }
}

}  // namespace

fs::path findGit(const build::Environment& env, const fs::path& folder) {
    const auto path = env.find("PATH");
    if (path == env.end()) {
        return {};
    }
    std::size_t start = 0;
    while (start <= path->second.size()) {
        std::size_t end = path->second.find(';', start);
        end = end == std::string::npos ? path->second.size() : end;
        std::string entry = trimmed(path->second.substr(start, end - start));
        start = end + 1;
        entry.erase(std::remove(entry.begin(), entry.end(), '"'), entry.end());
        const fs::path place = pathFrom(entry, {});
        if (entry.empty() || !place.is_absolute()) {
            continue;   // "." and the like: the current folder's
        }
        const paths::CheckedPath checked = paths::CheckedPath::check(place.wstring());
        if (!checked.isLocal() || (!folder.empty() && paths::isUnder(checked, paths::CheckedPath::check(folder.wstring())))) {
            continue;
        }
        const fs::path found = build::findOnPath("git", {{"PATH", entry}});
        if (!found.empty()) {
            return found;
        }
    }
    return {};
}

Found findRepository(const fs::path& folder) {
    Found result;
    if (folder.empty() || !isLocal(folder)) {
        result.problem = folder.empty() ? "" : "git isn't used for a folder that isn't on this computer";
        return result;
    }
    std::error_code ec;
    fs::path root = fs::absolute(folder, ec).lexically_normal();
    if (!root.has_filename()) {
        root = root.parent_path();   // a trailing separator
    }
    for (;; root = root.parent_path()) {
        const fs::path dot = root / ".git";
        if (!isLocal(dot)) {
            result.problem = shown(dot) + " leads off this computer";
            return result;
        }
        if (fs::exists(dot, ec)) {
            break;
        }
        if (root == root.parent_path()) {
            return result;
        }
    }
    Repository& found = result.repository;
    found.root = root;
    found.gitDir = root / ".git";
    if (fs::is_regular_file(found.gitDir, ec)) {
        const std::string text = smallFile(found.gitDir);
        constexpr const char* kMark = "gitdir:";
        if (!startsWith(text, kMark)) {
            result.problem = shown(found.gitDir) + " isn't a git folder or a link to one";
            return result;
        }
        found.gitDir = pathFrom(trimmed(text.substr(std::string(kMark).size())), root);
    }
    if (!isLocal(found.gitDir)) {
        result.problem = "its .git file names a place off this computer: " + shown(found.gitDir);
        return result;
    }
    found.commonDir = found.gitDir;
    if (fs::is_regular_file(found.gitDir / "commondir", ec)) {
        found.commonDir = pathFrom(trimmed(smallFile(found.gitDir / "commondir")), found.gitDir);
    }
    if (!isLocal(found.commonDir)) {
        result.problem = "its git folder names a place off this computer: " + shown(found.commonDir);
        return result;
    }
    for (const char* name : {"config", "objects", "objects/info", "objects/pack", "refs", "info", "packed-refs", "hooks"}) {
        if (!isLocal(found.commonDir / name)) {
            result.problem = shown(found.commonDir / name) + " leads off this computer";
            return result;
        }
    }
    for (const char* name : {"HEAD", "index", "config.worktree", "modules"}) {
        if (!isLocal(found.gitDir / name)) {
            result.problem = shown(found.gitDir / name) + " leads off this computer";
            return result;
        }
    }
    result.found = true;
    return result;
}

Client::Client(fs::path git, Repository repository, fs::path emptyFolder)
    : git_(std::move(git)), repository_(std::move(repository)), empty_(std::move(emptyFolder)) {
    std::error_code ec;
    fs::create_directories(empty_, ec);
    if (!fs::is_directory(empty_, ec) || !fs::is_empty(empty_, ec)) {
        throw std::runtime_error("git::Client: " + shown(empty_) + " must be an empty folder");
    }
}

Found findRepository(Runner& runner, const std::string& folder, const fs::path& copy, std::string& version) {
    Found result;
    const auto ask = [&](std::vector<std::string> args) {
        std::vector<std::string> all = safeArguments(kNoHooksThere, {});
        all.insert(all.begin(), "git");
        all.insert(all.end(), args.begin(), args.end());
        return runner.run(callThere(folder, std::move(all), true));
    };
    const Output said = ask({"--version"});
    if (!said.ok()) {
        result.problem = "git doesn't run there: " + trimmed(said.err);
        return result;
    }
    version = trimmed(said.out);
    // Runs nothing that the repository names.
    const Output found = ask({"rev-parse", "--is-inside-work-tree", "--show-toplevel", "--absolute-git-dir", "--git-common-dir"});
    if (!found.ok()) {
        if (found.err.find("not a git repository") == std::string::npos) {
            result.problem = trimmed(found.err);   // owned by somebody else, for one
        }
        return result;
    }
    std::vector<std::string> lines;
    for (std::size_t from = 0; from < found.out.size();) {
        std::size_t end = found.out.find('\n', from);
        end = end == std::string::npos ? found.out.size() : end;
        lines.push_back(found.out.substr(from, end - from));
        from = end + 1;
    }
    if (lines.size() != 4 || lines[0] != "true" || lines[1].empty() || lines[1][0] != '/' || lines[2].empty() || lines[2][0] != '/' || lines[3].empty()) {
        result.problem = "git there says something odd about the folder";
        return result;
    }
    if (lines[1] != folder) {
        result.problem = "the repository's top is " + lines[1] + ": open that folder to use git";
        return result;
    }
    result.repository.root = copy;
    result.repository.there = {lines[1], lines[2], lines[3][0] == '/' ? lines[3] : folder + "/" + lines[3]};
    result.found = true;
    return result;
}

Client::Client(std::shared_ptr<Runner> runner, Repository repository) : runner_(std::move(runner)), repository_(std::move(repository)) {
    if (runner_ == nullptr || repository_.there.root.empty()) {
        throw std::runtime_error("git::Client: a repository on a host needs its runner and its place there");
    }
}

Client::~Client() {
    stop();
}

void Client::stop() {
    if (runner_ != nullptr) {
        runner_->stop();
    }
    std::lock_guard<std::mutex> lock(runningMutex_);
    stopped_ = true;
    for (build::Process* process : running_) {
        process->kill();
    }
}

Output Client::run(const std::vector<std::string>& args, const fs::path& cwd, const build::Environment& env, const ActOptions& options) {
    Output result;
    build::Process process;
    build::ProcessOptions start;
    start.args.push_back(git_.u8string());
    start.args.insert(start.args.end(), args.begin(), args.end());
    start.cwd = cwd;
    start.env = env;
    start.lowPriority = false;   // short, and the user waits for what it says
    start.input = !options.input.empty();
    std::atomic<bool> tooLong{false};
    start.rawOutput = [&](const char* data, std::size_t size) {
        if (result.out.size() + size > kMaxOutput) {
            tooLong = true;
            process.kill();
            return;
        }
        result.out.append(data, size);
    };
    start.errorLines = [&](const std::string& line) {
        if (result.err.size() + line.size() < kMaxSmallFile) {
            result.err += line + "\n";
        }
    };
    {
        std::lock_guard<std::mutex> lock(runningMutex_);
        if (stopped_) {
            result.err = "stopped";
            return result;
        }
        std::string error;
        if (!process.start(start, {}, [&result](int code) { result.exitCode = code; }, error)) {
            result.err = error;
            return result;
        }
        running_.insert(&process);
    }
    result.started = true;
    if (options.started) {
        options.started(process);
    }
    if (start.input) {
        process.write(options.input);
        process.closeInput();
    }
    process.wait();
    if (options.ended) {
        options.ended();
    }
    {
        std::lock_guard<std::mutex> lock(runningMutex_);
        running_.erase(&process);
    }
    if (tooLong) {
        result.exitCode = -1;
        result.err = "more than " + std::to_string(kMaxOutput >> 20) + " MB of output";
    }
    return result;
}

void Client::setQueryEnvironment(build::Environment& env) {
    dropRepositoryVariables(env);
    for (const std::string& name : kProgramVariables) {
        env.erase(name);
    }
    for (const auto& [name, value] : kQueryVariables) {
        env[name] = value;
    }
    env["NoDefaultCurrentDirectoryInExePath"] = "1";
}

std::vector<std::string> Client::queryArguments(const std::vector<std::string>& filters) const {
    return safeArguments(runner_ != nullptr ? kNoHooksThere : empty_.generic_u8string(), filters);
}

Client::Stamp Client::stampOf(const fs::path& file) {
    Stamp stamp;
    stamp.file = file;
    std::error_code ec;
    stamp.exists = fs::is_regular_file(file, ec);
    if (stamp.exists) {
        stamp.size = fs::file_size(file, ec);
        stamp.time = fs::last_write_time(file, ec);
    }
    return stamp;
}

ConfigReport Client::config() {
    std::lock_guard<std::mutex> lock(configMutex_);
    if (runner_ != nullptr) {
        const auto now = std::chrono::steady_clock::now();
        if (!configRead_ || now - configTime_ > kConfigAge) {
            config_ = readConfigThere();
            configTime_ = now;
            configRead_ = true;
        }
        return config_;
    }
    if (configRead_ && std::all_of(stamps_.begin(), stamps_.end(), [](const Stamp& stamp) { return stampOf(stamp.file) == stamp; })) {
        return config_;
    }
    std::vector<Stamp> stamps;
    config_ = readConfig(stamps);
    stamps_ = std::move(stamps);
    configRead_ = true;
    return config_;
}

// On a host git may read it all by itself: a path there isn't one that Windows would sign in to another computer for.
ConfigReport Client::readConfigThere() {
    ConfigReport report;
    std::vector<std::string> args = queryArguments({});
    args.insert(args.end(), {"config", "--list", "--includes", "--show-scope", "-z"});
    const Output listed = runThere(std::move(args), true, {});
    if (!listed.ok()) {
        report.problem = "its config can't be read: " + trimmed(listed.err);
        return report;
    }
    std::set<std::string> filters;
    for (std::size_t from = 0; from < listed.out.size();) {   // scope, then key and value
        const std::size_t scopeEnd = listed.out.find('\0', from);
        const std::size_t end = scopeEnd == std::string::npos ? scopeEnd : listed.out.find('\0', scopeEnd + 1);
        if (end == std::string::npos) {
            report.problem = "its config can't be read";
            return report;
        }
        const std::string scope = listed.out.substr(from, scopeEnd - from);
        const std::string entry = listed.out.substr(scopeEnd + 1, end - scopeEnd - 1);
        from = end + 1;
        const std::size_t line = entry.find('\n');
        if (scope != "system" && scope != "global" && scope != "command" && line != std::string::npos) {
            addFilter(entry.substr(0, line), entry.substr(line + 1), filters);
        }
    }
    reportFilters(filters, report);
    return report;
}

// Read a file at a time by `git config --file --no-includes`, from outside the repository: git in it follows core.worktree and
// include.path before it has shown them.
ConfigReport Client::readConfig(std::vector<Stamp>& stamps) {
    ConfigReport report;
    // The objects of another repository, which may name another's.
    std::deque<fs::path> alternates{repository_.commonDir / "objects"};
    for (std::size_t seen = 0; !alternates.empty(); ++seen) {
        const fs::path objects = alternates.front();
        alternates.pop_front();
        if (seen >= kMaxAlternates || !isLocal(objects)) {
            report.problem = "it borrows objects from " + shown(objects) + ", which isn't on this computer";
            return report;
        }
        const fs::path file = objects / "info" / "alternates";
        if (!isLocal(file)) {
            report.problem = shown(file) + " leads off this computer";
            return report;
        }
        stamps.push_back(stampOf(file));
        if (!stamps.back().exists) {
            continue;
        }
        const std::string text = smallFile(file);
        for (std::size_t from = 0; from < text.size();) {
            std::size_t end = text.find('\n', from);
            end = end == std::string::npos ? text.size() : end;
            const std::string line = trimmed(text.substr(from, end - from));
            from = end + 1;
            if (!line.empty() && line[0] != '#') {
                alternates.push_back(pathFrom(line, objects));
            }
        }
    }

    build::Environment env = build::currentEnvironment();
    setQueryEnvironment(env);
    env["GIT_CEILING_DIRECTORIES"] = empty_.parent_path().generic_u8string();
    std::deque<fs::path> files{repository_.commonDir / "config", repository_.gitDir / "config.worktree"};
    std::set<fs::path> read;
    std::set<std::string> filters;
    while (!files.empty()) {
        const fs::path file = files.front();
        files.pop_front();
        if (!read.insert(file).second) {
            continue;
        }
        if (read.size() > kMaxIncludes) {
            report.problem = "its config includes too many files";
            return report;
        }
        stamps.push_back(stampOf(file));
        if (!stamps.back().exists) {
            continue;
        }
        const Output listed = run({"config", "--file", file.generic_u8string(), "--no-includes", "--list", "-z"}, empty_, env, {});
        if (!listed.ok()) {
            report.problem = "its config can't be read: " + trimmed(listed.err);
            return report;
        }
        for (std::size_t from = 0; from < listed.out.size();) {
            std::size_t end = listed.out.find('\0', from);
            end = end == std::string::npos ? listed.out.size() : end;
            const std::string entry = listed.out.substr(from, end - from);
            from = end + 1;
            const std::size_t line = entry.find('\n');
            const std::string key = entry.substr(0, line);
            const std::string value = line == std::string::npos ? std::string() : entry.substr(line + 1);
            const std::string name = lowered(key);
            addFilter(key, value, filters);
            if (value.empty() || isAddressKey(name)) {
                continue;
            }
            std::string text = value;
            if (startsWith(text, "~/")) {
                const std::string own = env.count("HOME") != 0 ? env.at("HOME") : env.count("USERPROFILE") != 0 ? env.at("USERPROFILE") : "";
                text = own.empty() ? text : own + text.substr(1);
            }
            const bool home = text[0] == '~' || startsWith(text, "%(prefix)");
            const bool network = startsWith(text, "//") || startsWith(text, "\\\\");
            if (!network && (!isPathKey(name) || home) && !(text.size() > 2 && text[1] == ':' && (text[2] == '/' || text[2] == '\\'))) {
                if (home && isInclude(name)) {
                    report.problem = "its config includes a file by " + value + ": git isn't run for it";
                    return report;
                }
                continue;
            }
            const fs::path base = name == "core.worktree" ? repository_.gitDir : isInclude(name) ? file.parent_path() : repository_.root;
            const fs::path place = pathFrom(text, base);
            if (!isLocal(place)) {
                report.problem = "its config names a place off this computer: " + key + " = " + value;
                return report;
            }
            if (name == "core.worktree") {
                std::error_code ec;
                if (!fs::equivalent(place, repository_.root, ec)) {
                    report.problem = "its config puts the work tree in another folder: " + value;
                    return report;
                }
            }
            if (isInclude(name)) {
                files.push_back(place);
            }
        }
    }
    reportFilters(filters, report);
    return report;
}

Output Client::runThere(std::vector<std::string> args, bool query, const ActOptions& options) {
    args.insert(args.begin(), "git");
    Runner::Call call = callThere(repository_.there.root, std::move(args), query);
    call.input = options.input;
    call.started = options.startedThere;
    call.ask = options.ask;
    Output result = runner_->run(call);
    if (options.ended) {
        options.ended();
    }
    return result;
}

std::vector<std::optional<std::string>> Client::stateFiles(const std::vector<std::string>& names) {
    std::vector<std::optional<std::string>> found(names.size());
    if (runner_ == nullptr) {
        for (std::size_t i = 0; i < names.size(); ++i) {
            const fs::path file = repository_.gitDir / fs::u8path(names[i]);
            std::error_code ec;
            if (fs::is_regular_file(file, ec) && fs::file_size(file, ec) <= kMaxStateFile) {
                std::ifstream in(file, std::ios::binary);
                found[i] = std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
        }
        return found;
    }
    // In one go: "1" and the file, or "0", with a NUL after each.
    std::vector<std::string> args = {"sh", "-c",
                                     "for f; do if [ -f \"$f\" ] && [ \"$(wc -c < \"$f\")\" -le " + std::to_string(kMaxStateFile) +
                                         " ]; then printf 1; cat \"$f\"; else printf 0; fi; printf '\\000'; done",
                                     "sh"};
    args.insert(args.end(), names.begin(), names.end());
    const Output output = runner_->run(callThere(repository_.there.gitDir, std::move(args), true));
    std::size_t from = 0;
    for (std::size_t i = 0; output.ok() && i < names.size(); ++i) {
        const std::size_t end = output.out.find('\0', from);
        if (end == std::string::npos) {
            break;
        }
        if (output.out[from] == '1') {
            found[i] = output.out.substr(from + 1, end - from - 1);
        }
        from = end + 1;
    }
    return found;
}

bool Client::filtersOff() {
    return !trusted_ && !config().filters.empty();
}

Output Client::query(const std::vector<std::string>& args) {
    const ConfigReport report = config();
    if (!report.problem.empty()) {
        Output refused;
        refused.err = report.problem;
        return refused;
    }
    std::vector<std::string> all = queryArguments(trusted_ ? std::vector<std::string>() : report.filters);
    all.insert(all.end(), args.begin(), args.end());
    if (runner_ != nullptr) {
        return runThere(std::move(all), true, {});
    }
    build::Environment env = build::currentEnvironment();
    setQueryEnvironment(env);
    return run(all, repository_.root, env, {});
}

Output Client::act(const std::vector<std::string>& args, const ActOptions& options) {
    const ConfigReport report = config();
    if (!report.problem.empty()) {
        Output refused;
        refused.err = report.problem;
        return refused;
    }
    std::vector<std::string> all = kActArguments;
    all.insert(all.end(), args.begin(), args.end());
    if (runner_ != nullptr) {
        return runThere(std::move(all), false, options);
    }
    build::Environment env = build::currentEnvironment();
    dropRepositoryVariables(env);
    for (const auto& [name, value] : kActVariables) {
        env[name] = value;
    }
    for (const auto& [name, value] : options.env) {
        env[name] = value;
    }
    return run(all, repository_.root, env, options);
}

Output Client::blob(const std::string& spec, bool raw) {
    if (raw || filtersOff()) {
        return query({"cat-file", "blob", spec});
    }
    return query({"cat-file", "--filters", spec});
}

}  // namespace git
