#include "build/session.h"

#include "text.h"

#include <cmakemodel/fileapi.h>

#include <algorithm>

#include <cstdio>

namespace build {

namespace {

std::string seconds(double s) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f s", s);
    return buffer;
}

std::string plural(std::size_t n, const char* word) {
    return std::to_string(n) + " " + word + (n == 1 ? "" : "s");
}

} // namespace

const char* actionName(Action action) {
    switch (action) {
    case Action::Configure:
        return "Configure";
    case Action::Build:
        return "Build";
    case Action::Rebuild:
        return "Rebuild";
    case Action::Clean:
        return "Clean";
    }
    return "";
}

BuildSession::BuildSession(std::filesystem::path devEnvCache) : devEnvCache_(std::move(devEnvCache)) {
    loader_ = std::thread(&BuildSession::loaderMain, this);
}

BuildSession::~BuildSession() {
    cancel();
    if (worker_.joinable()) {
        worker_.join();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loaderStop_ = true;
    }
    loaderWake_.notify_all();
    loader_.join();
}

void BuildSession::loadTargetsLater(const BuildChoice& choice) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loaderWanted_ = choice;
    }
    loaderWake_.notify_all();
}

void BuildSession::loaderMain() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        loaderWake_.wait(lock, [this]() { return loaderStop_ || loaderWanted_.has_value(); });
        if (loaderStop_) {
            return;
        }
        const BuildChoice choice = *loaderWanted_;
        loaderWanted_.reset();
        lock.unlock();
        loadTargets(choice);
        lock.lock();
    }
}

void BuildSession::setFolder(const std::filesystem::path& folder) {
    readFolder(folder);
    refreshTargets();
}

void BuildSession::readFolder(const std::filesystem::path& folder) {
    Presets presets = folder.empty() ? Presets{} : loadPresets(folder);
    std::lock_guard<std::mutex> lock(mutex_);
    const bool sameFolder = folder == folder_;
    folder_ = folder;
    presets_ = std::move(presets);
    const std::vector<BuildChoice> choices = presets_.choices();
    if (!presets_.choice(selected_)) {
        selected_ = choices.empty() ? "" : choices.front().id;
    }
    if (!sameFolder && !status_.running) {
        status_ = Status{};
        diagnostics_.clear();
    }
    bump();
}

void BuildSession::refreshTargets() {
    std::optional<BuildChoice> choice;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        choice = presets_.choice(selected_);
    }
    if (choice) {
        loadTargetsLater(*choice);
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        targets_.clear();
        model_.reset();
        bump();
    }
}

void BuildSession::loadTargets(const BuildChoice& choice) {
    std::filesystem::path buildDir;
    std::string configuration;
    std::uint64_t read = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        read = ++targetReads_;
        const ConfigurePreset* c = presets_.findConfigure(choice.configurePreset);
        const BuildPreset* b = presets_.findBuild(choice.buildPreset);
        if (c != nullptr) {
            buildDir = c->binaryDir;
            auto type = c->cacheVariables.find("CMAKE_BUILD_TYPE");
            configuration = type != c->cacheVariables.end() ? type->second : "";
        }
        if (b != nullptr && !b->configuration.empty()) {
            configuration = b->configuration;
        }
    }
    std::vector<TargetInfo> targets;
    std::shared_ptr<const cmakemodel::Model> model;
    if (!buildDir.empty()) {
        const cmakemodel::LoadResult loaded = cmakemodel::loadFileApi(buildDir.u8string(), configuration.empty() ? "Debug" : configuration);
        if (loaded.ok()) {
            model = std::make_shared<const cmakemodel::Model>(loaded.model);
        }
        for (const cmakemodel::Target& t : loaded.model.targets) {
            if (t.kind == cmakemodel::ProductKind::Generated || t.type == cmakemodel::TargetType::InterfaceLibrary) {
                continue;
            }
            TargetInfo info;
            info.name = t.name;
            info.type = text::lower(cmakemodel::toString(t.type));
            info.kind = text::lower(cmakemodel::toString(t.kind));
            if (!t.artifacts.empty()) {
                const std::filesystem::path a = std::filesystem::u8path(t.artifacts.front());
                info.artifact = (a.is_absolute() ? a : buildDir / a).lexically_normal().u8string();
            }
            targets.push_back(std::move(info));
        }
        std::stable_sort(targets.begin(), targets.end(), [](const TargetInfo& a, const TargetInfo& b) {
            const bool appA = a.kind == "application";
            const bool appB = b.kind == "application";
            return appA != appB ? appA : a.name < b.name;
        });
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (selected_ != choice.id || read < targetsFrom_) {
        return;   // the selection moved on, or a later read already stored its result
    }
    targetsFrom_ = read;
    model_ = std::move(model);
    if (targets != targets_) {
        targets_ = std::move(targets);
        bump();
    }
}

std::vector<TargetInfo> BuildSession::targets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return targets_;
}

std::shared_ptr<const cmakemodel::Model> BuildSession::model() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return model_;
}

std::string BuildSession::selectedTarget() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selectedTarget_;
}

bool BuildSession::selectTarget(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string wanted = name == "all" ? "" : name;
    if (!wanted.empty() && !targets_.empty() &&
        std::none_of(targets_.begin(), targets_.end(), [&](const TargetInfo& t) { return t.name == wanted; })) {
        return false;
    }
    if (selectedTarget_ != wanted) {
        selectedTarget_ = wanted;
        bump();
    }
    return true;
}

std::filesystem::path BuildSession::folder() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return folder_;
}

Presets BuildSession::presets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return presets_;
}

std::vector<BuildChoice> BuildSession::choices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return presets_.choices();
}

std::string BuildSession::selected() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return selected_;
}

bool BuildSession::select(const std::string& id) {
    std::optional<BuildChoice> choice;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        choice = presets_.choice(id);
        if (!choice) {
            return false;
        }
        if (selected_ == id) {
            return true;
        }
        selected_ = id;
        targets_.clear();
        model_.reset();
        bump();
    }
    loadTargetsLater(*choice);
    return true;
}

std::filesystem::path BuildSession::binaryDir() const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::optional<BuildChoice> choice = presets_.choice(selected_);
    const ConfigurePreset* preset = choice ? presets_.findConfigure(choice->configurePreset) : nullptr;
    return preset != nullptr ? preset->binaryDir : std::filesystem::path();
}

std::filesystem::path BuildSession::cmakeExe() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cmake_;
}

bool BuildSession::start(Action action, const std::string& target, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.running) {
        error = std::string(actionName(status_.action)) + " is already running";
        return false;
    }
    const std::optional<BuildChoice> choice = presets_.choice(selected_);
    if (!choice) {
        error = folder_.empty() ? "no folder is open" : "the folder has nothing to build (no CMakeLists.txt or CMakePresets.json)";
        return false;
    }
    if (worker_.joinable()) {
        worker_.join();   // the last run's thread, already past its last lock
    }
    const std::string resolvedTarget = target == "all" ? "" : (target.empty() ? selectedTarget_ : target);
    status_.running = true;
    status_.action = action;
    status_.choice = choice->id;
    status_.target = resolvedTarget;
    status_.errors = 0;
    status_.warnings = 0;
    status_.summary = std::string(actionName(action)) + " " + choice->displayName + "...";
    status_.firstLine = firstLine_ + output_.size();
    diagnostics_.clear();
    cancelRequested_ = false;
    bump();
    worker_ = std::thread(&BuildSession::run, this, action, *choice, resolvedTarget);
    return true;
}

void BuildSession::cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!status_.running) {
            return;
        }
        cancelRequested_ = true;
    }
    process_.kill();
}

bool BuildSession::waitIdle(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_.wait_for(lock, timeout, [this]() { return !status_.running; });
}

Status BuildSession::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

std::vector<std::string> BuildSession::output(std::size_t from, std::size_t& next) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> lines;
    const std::size_t begin = (std::max)(from, firstLine_);
    for (std::size_t i = begin; i < firstLine_ + output_.size(); ++i) {
        lines.push_back(output_[i - firstLine_]);
    }
    next = firstLine_ + output_.size();
    return lines;
}

std::vector<Diagnostic> BuildSession::diagnostics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return diagnostics_;
}

void BuildSession::line(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    output_.push_back(text);
    while (output_.size() > kMaxOutputLines) {
        output_.pop_front();
        ++firstLine_;
    }
    bump();
}

void BuildSession::fail(const std::string& message) {
    line("error: " + message);
    Diagnostic d;
    d.message = message;
    d.tool = "ide";
    std::lock_guard<std::mutex> lock(mutex_);
    ++status_.errors;
    diagnostics_.push_back(std::move(d));
    bump();
}

bool BuildSession::prepareEnvironment(const ConfigurePreset& preset) {
    if (env_ && !cmake_.empty()) {
        return true;
    }
    Environment env = currentEnvironment();
    if (!devEnv_) {
        line("Finding the Visual Studio build environment...");
        std::string error;
        devEnv_ = captureDevEnvironment(devEnvCache_, error);
        if (!devEnv_ && preset.needsDevEnvironment()) {
            fail(error);
            return false;
        }
    }
    if (devEnv_) {
        env = devEnv_->apply(env);
    }
    env["VSLANG"] = "1033";   // English messages, which the problem parser reads
    std::filesystem::path cmake = findOnPath("cmake", env);
    if (cmake.empty() && devEnv_) {
        const std::filesystem::path bundled = devEnv_->installPath / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe";
        std::error_code ec;
        if (std::filesystem::exists(bundled, ec)) {
            cmake = bundled;
        }
    }
    if (cmake.empty()) {
        fail("cmake.exe was not found (not on PATH, not in Visual Studio)");
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    env_ = std::move(env);
    cmake_ = cmake;
    return true;
}

bool BuildSession::step(const std::vector<std::string>& args, const std::filesystem::path& buildDir, int& exitCode) {
    std::filesystem::path folder;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) {
            return false;
        }
        folder = folder_;
    }
    line("> " + commandLine(args));
    DiagnosticParser parser(folder, buildDir);
    const auto addDiagnostics = [this](std::vector<Diagnostic> found) {
        if (found.empty()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        for (Diagnostic& d : found) {
            if (d.severity == Severity::Error) {
                ++status_.errors;
            } else if (d.severity == Severity::Warning) {
                ++status_.warnings;
            }
            diagnostics_.push_back(std::move(d));
        }
        bump();
    };
    ProcessOptions options;
    options.args = args;
    options.cwd = folder;
    options.env = env_;
    std::string error;
    exitCode = -1;
    if (!process_.start(options, [&](const std::string& text) {
            line(text);
            addDiagnostics(parser.feed(text));
        }, [&](int code) { exitCode = code; }, error)) {
        fail(error);
        return false;
    }
    // Cancel may have come between the check above and the start: kill what just started.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (cancelRequested_) {
            process_.kill();
        }
    }
    process_.wait();
    addDiagnostics(parser.finish());
    return exitCode == 0;
}

void BuildSession::run(Action action, BuildChoice choice, std::string target) {
    const auto started = std::chrono::steady_clock::now();
    ConfigurePreset configure;
    std::optional<BuildPreset> buildPreset;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (const ConfigurePreset* c = presets_.findConfigure(choice.configurePreset)) {
            configure = *c;
        }
        if (const BuildPreset* b = presets_.findBuild(choice.buildPreset)) {
            buildPreset = *b;
        }
    }
    line("== " + std::string(actionName(action)) + " " + choice.displayName + " ==");
    int exitCode = 0;
    bool ok = prepareEnvironment(configure);
    const std::string cmake = cmake_.u8string();
    std::error_code ec;
    // Configured, and with a File API reply to list the targets from (a folder configured outside the IDE may have none).
    // And, for a generator that writes one, with the compile_commands.json the editor reads its flags from.
    const bool configured = !configure.binaryDir.empty() && std::filesystem::exists(configure.binaryDir / "CMakeCache.txt", ec) &&
                            std::filesystem::exists(configure.binaryDir / ".cmake" / "api" / "v1" / "reply", ec) &&
                            (!configure.writesCompileCommands() || std::filesystem::exists(configure.binaryDir / "compile_commands.json", ec));
    if (ok && (action == Action::Configure || !configured)) {
        // The File API reply (targets, for the picker and the explorer) is written by the configure that follows.
        std::filesystem::create_directories(configure.binaryDir, ec);
        cmakemodel::requestQueries(configure.binaryDir.u8string());
        std::vector<std::string> args{cmake};
        if (configure.builtIn) {
            args.insert(args.end(), {"-S", folder().u8string(), "-B", configure.binaryDir.u8string(), "-G",
                                     configure.generator});
            for (const auto& [name, value] : configure.cacheVariables) {
                args.push_back("-D" + name + "=" + value);
            }
        } else {
            args.insert(args.end(), {"--preset", configure.name});
        }
        // The editor's flags (cpptools::compileFlagsFor); a preset that sets this itself is left alone.
        if (configure.cacheVariables.count("CMAKE_EXPORT_COMPILE_COMMANDS") == 0) {
            args.push_back("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON");
        }
        ok = step(args, configure.binaryDir, exitCode);
    }
    if (ok && action != Action::Configure) {
        std::vector<std::string> args{cmake, "--build"};
        if (buildPreset) {
            args.insert(args.end(), {"--preset", buildPreset->name});
        } else {
            args.push_back(configure.binaryDir.u8string());
        }
        if (action == Action::Clean) {
            args.insert(args.end(), {"--target", "clean"});
        } else if (!target.empty()) {
            args.insert(args.end(), {"--target", target});
        }
        if (action == Action::Rebuild) {
            args.push_back("--clean-first");
        }
        if (!configure.needsDevEnvironment()) {
            args.push_back("--parallel");   // MSBuild builds one project at a time without it; Ninja is parallel anyway
        }
        ok = step(args, configure.binaryDir, exitCode);
    }
    loadTargets(choice);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::string summary;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.hasRun = true;
        status_.succeeded = ok;
        status_.cancelled = cancelRequested_;
        status_.exitCode = exitCode;
        status_.seconds = took;
        const std::string what = actionName(action);
        if (status_.cancelled) {
            summary = what + " cancelled";
        } else if (ok) {
            summary = what + " succeeded (" + seconds(took) + ")" + (status_.warnings > 0 ? ", " + plural(status_.warnings, "warning") : "");
        } else {
            summary = what + " failed" + (status_.errors > 0 ? ": " + plural(status_.errors, "error") : "") + " (" + seconds(took) + ")";
        }
        status_.summary = summary;
    }
    line("== " + summary + " ==");
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.running = false;
        bump();
    }
    idle_.notify_all();
}

} // namespace build
