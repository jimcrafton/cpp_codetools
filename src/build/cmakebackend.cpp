#include "build/cmakebackend.h"

#include "text.h"

#include <cmakemodel/fileapi.h>

#include <algorithm>

namespace build {

CMakeBackend::CMakeBackend(std::filesystem::path folder, std::shared_ptr<DevEnvironmentSource> devEnv)
    : folder_(std::move(folder)), devEnv_(devEnv ? std::move(devEnv) : std::make_shared<DevEnvironmentSource>()) {
    presets_ = loadPresets(folder_);
    loader_ = std::thread(&CMakeBackend::loaderMain, this);
}

CMakeBackend::~CMakeBackend() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loaderStop_ = true;
    }
    loaderWake_.notify_all();
    loader_.join();
}

void CMakeBackend::reload() {
    Presets presets = loadPresets(folder_);
    std::lock_guard<std::mutex> lock(mutex_);
    presets_ = std::move(presets);
    bump();
}

std::vector<Choice> CMakeBackend::choices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Choice> out;
    for (const BuildChoice& c : presets_.choices()) {
        out.push_back({c.id, c.displayName});
    }
    return out;
}

ConfigurePreset CMakeBackend::configureOf(const std::string& choice) const {
    const std::optional<BuildChoice> c = presets_.choice(choice);
    const ConfigurePreset* preset = c ? presets_.findConfigure(c->configurePreset) : nullptr;
    return preset != nullptr ? *preset : ConfigurePreset{};
}

std::optional<BuildPreset> CMakeBackend::buildPresetOf(const std::string& choice) const {
    const std::optional<BuildChoice> c = presets_.choice(choice);
    const BuildPreset* preset = c ? presets_.findBuild(c->buildPreset) : nullptr;
    return preset != nullptr ? std::optional<BuildPreset>(*preset) : std::nullopt;
}

std::filesystem::path CMakeBackend::buildDir(const std::string& choice) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return configureOf(choice).binaryDir;
}

Presets CMakeBackend::presets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return presets_;
}

std::shared_ptr<const cmakemodel::Model> CMakeBackend::model() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return model_;
}

std::filesystem::path CMakeBackend::cmakeExe() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cmake_;
}

void CMakeBackend::watch(const std::string& choice) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (watched_ == choice) {
        return;
    }
    watched_ = choice;
    targets_.clear();
    model_.reset();
    bump();
}

void CMakeBackend::refreshTargets() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (presets_.choice(watched_)) {
            loaderWanted_ = watched_;
        } else {
            targets_.clear();
            model_.reset();
            bump();
            return;
        }
    }
    loaderWake_.notify_all();
}

void CMakeBackend::loaderMain() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        loaderWake_.wait(lock, [this]() { return loaderStop_ || loaderWanted_.has_value(); });
        if (loaderStop_) {
            return;
        }
        const std::string choice = *loaderWanted_;
        loaderWanted_.reset();
        lock.unlock();
        readTargetsNow(choice);
        lock.lock();
    }
}

void CMakeBackend::readTargetsNow(const std::string& choice) {
    std::filesystem::path buildDir;
    std::string configuration;
    std::uint64_t read = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        read = ++targetReads_;
        const ConfigurePreset c = configureOf(choice);
        buildDir = c.binaryDir;
        auto type = c.cacheVariables.find("CMAKE_BUILD_TYPE");
        configuration = type != c.cacheVariables.end() ? type->second : "";
        const std::optional<BuildPreset> b = buildPresetOf(choice);
        if (b && !b->configuration.empty()) {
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
    if (watched_ != choice || read < targetsFrom_) {
        return;   // the watched choice moved on, or a later read already stored its result
    }
    targetsFrom_ = read;
    model_ = std::move(model);
    if (targets != targets_) {
        targets_ = std::move(targets);
        bump();
    }
}

std::vector<TargetInfo> CMakeBackend::targets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return targets_;
}

std::filesystem::path CMakeBackend::outputOf(const std::string& choice, const std::string& target) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (choice != watched_) {
        return {};
    }
    for (const TargetInfo& t : targets_) {
        if (t.name == target) {
            return std::filesystem::u8path(t.artifact);
        }
    }
    return {};
}

bool CMakeBackend::prepare(const std::string& choice, Environment& out, const std::function<void(const std::string&)>& say,
                           std::string& error) {
    ConfigurePreset preset;
    const Directories folders = directories();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (env_ && !cmake_.empty() && envFolders_ == folders) {
            out = *env_;
            return true;
        }
        preset = configureOf(choice);
    }
    Environment env = currentEnvironment();
    if (!devEnv_->captured()) {
        say("Finding the Visual Studio build environment...");
    }
    std::string devError;
    const std::optional<DevEnvironment> dev = devEnv_->get(devError);
    if (!dev && preset.needsDevEnvironment()) {
        error = devError;
        return false;
    }
    if (dev) {
        env = dev->apply(env);
    }
    env = folders.apply(env);
    env["VSLANG"] = "1033";   // English messages, which the problem parser reads
    std::filesystem::path cmake = findOnPath("cmake", env);
    if (cmake.empty() && dev) {
        const std::filesystem::path bundled = dev->installPath / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "CMake" / "bin" / "cmake.exe";
        std::error_code ec;
        if (std::filesystem::exists(bundled, ec)) {
            cmake = bundled;
        }
    }
    if (cmake.empty()) {
        error = "cmake.exe was not found (not on PATH, not in Visual Studio)";
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    env_ = env;
    envFolders_ = folders;
    cmake_ = cmake;
    out = std::move(env);
    return true;
}

bool CMakeBackend::needsConfigure(const std::string& choice) const {
    ConfigurePreset configure;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configure = configureOf(choice);
    }
    std::error_code ec;
    // Configured, and with a File API reply to list the targets from (a folder configured outside the IDE may have none).
    // And, for a generator that writes one, with the compile_commands.json the editor reads its flags from.
    const bool configured = !configure.binaryDir.empty() && std::filesystem::exists(configure.binaryDir / "CMakeCache.txt", ec) &&
                            std::filesystem::exists(configure.binaryDir / ".cmake" / "api" / "v1" / "reply", ec) &&
                            (!configure.writesCompileCommands() || std::filesystem::exists(configure.binaryDir / "compile_commands.json", ec));
    return !configured;
}

std::vector<std::string> CMakeBackend::configureCommand(const std::string& choice) {
    ConfigurePreset configure;
    std::string cmake;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configure = configureOf(choice);
        cmake = cmake_.u8string();
    }
    // The File API reply (targets, for the picker and the explorer) is written by the configure that follows.
    std::error_code ec;
    std::filesystem::create_directories(configure.binaryDir, ec);
    cmakemodel::requestQueries(configure.binaryDir.u8string());
    std::vector<std::string> args{cmake};
    if (configure.builtIn) {
        args.insert(args.end(), {"-S", folder_.u8string(), "-B", configure.binaryDir.u8string(), "-G", configure.generator});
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
    return args;
}

std::vector<std::string> CMakeBackend::buildCommand(const std::string& choice, Action action, const std::string& target) {
    ConfigurePreset configure;
    std::optional<BuildPreset> buildPreset;
    std::string cmake;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        configure = configureOf(choice);
        buildPreset = buildPresetOf(choice);
        cmake = cmake_.u8string();
    }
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
    return args;
}

bool CMakeBackend::buildSteps(const std::string& choice, Action action, const std::string& target, std::vector<BuildStep>& steps,
                              std::string& /*error*/) {
    BuildStep step;
    step.command = buildCommand(choice, action, target);
    steps.push_back(std::move(step));
    return true;
}

std::unique_ptr<OutputParser> CMakeBackend::parser(const std::string& choice) const {
    return std::make_unique<DiagnosticParser>(folder_, buildDir(choice));
}

} // namespace build
