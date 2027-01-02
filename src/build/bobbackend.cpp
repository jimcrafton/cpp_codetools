#include "build/bobbackend.h"
#include "build/installer.h"
#include "build/process.h"

#include <algorithm>
#include <fstream>
#include <set>

namespace build {

namespace {

std::mutex& toolOptionsMutex() {
    static std::mutex m;
    return m;
}

BobToolOptions& toolOptions() {
    static BobToolOptions options;
    return options;
}

std::filesystem::file_time_type modified(const std::filesystem::path& file, bool& exists) {
    std::error_code ec;
    const std::filesystem::file_time_type t = std::filesystem::last_write_time(file, ec);
    exists = !ec;
    return t;
}

std::string typeOf(bob::TargetKind kind) {
    switch (kind) {
    case bob::TargetKind::Uefi: return "EFI application";
    case bob::TargetKind::Lib: return "static library";
    case bob::TargetKind::Dll:
    case bob::TargetKind::BobDll: return "shared library";
    default: return "executable";
    }
}

// What bobc writes for one unit of a target: its output and the files beside it.
std::vector<std::filesystem::path> writtenFiles(const bob::Project& project, const bob::Profile& profile, const bob::Target& target,
                                                const bob::BuildUnit& unit) {
    if (const bob::Target* dll = unit.isMain ? nullptr : project.dllFor(target, unit.unit)) {
        return writtenFiles(project, profile, *dll, bob::BuildUnit{unit.unit, true});
    }
    const std::filesystem::path out = bob::unitOutput(project, profile, target, unit);
    std::vector<std::filesystem::path> files{out};
    const auto beside = [&](const char* extension) {
        std::filesystem::path p = out;
        files.push_back(p.replace_extension(extension));
    };
    if (!unit.isMain || target.kind == bob::TargetKind::Lib) {
        files.push_back(bob::unitInterface(project, profile, target, unit));
    } else if (target.kind == bob::TargetKind::Dll) {
        beside(".lib");
        beside(".h");
        beside(".exp");
    } else if (target.kind == bob::TargetKind::BobDll) {
        beside(".lib");
        beside(".bobi");
        beside(".h");
        beside(".exp");
    }
    if (unit.isMain && target.kind != bob::TargetKind::Lib && !target.linux) {   // with -g
        beside(".pdb");
        beside(".natvis");
    }
    return files;
}

// A module is compiled once for each system.
std::string rebuiltName(const bob::Target& target, const bob::BuildUnit& unit) {
    return (target.linux ? "linux " : "") + unit.unit.name;
}

} // namespace

void setBobToolOptions(const BobToolOptions& options) {
    std::lock_guard<std::mutex> lock(toolOptionsMutex());
    toolOptions() = options;
}

BobToolOptions bobToolOptions() {
    std::lock_guard<std::mutex> lock(toolOptionsMutex());
    return toolOptions();
}

bool hasBobDebugInfo(const std::filesystem::path& file, bool linuxProgram) {
    constexpr std::size_t kChunk = 1u << 20;
    const std::vector<std::string> marks = linuxProgram ? std::vector<std::string>{"gdb.inlined-script.bobDebug"}
                                                        : std::vector<std::string>{"RSDS", ".debug$S", ".debug_info"};   // a PDB's name, an .obj or .lib, a .a
    constexpr std::size_t kLongest = 27;
    std::ifstream in(file, std::ios::binary);
    std::string text;
    while (in) {
        const std::size_t kept = text.size() < kLongest ? text.size() : kLongest;
        text.erase(0, text.size() - kept);   // a mark may lie across two chunks
        text.resize(kept + kChunk);
        in.read(&text[kept], static_cast<std::streamsize>(kChunk));
        text.resize(kept + static_cast<std::size_t>(in.gcount()));
        for (const std::string& mark : marks) {
            if (text.find(mark) != std::string::npos) {
                return true;
            }
        }
    }
    return false;
}

BobBackend::BobBackend(std::filesystem::path folder) : folder_(std::move(folder)) {
    reload();
}

void BobBackend::reload() {
    bob::Project project;
    std::vector<std::string> errors;
    bob::readProject(folder_, project, errors);
    std::lock_guard<std::mutex> lock(mutex_);
    project_ = std::move(project);
    errors_ = std::move(errors);
    bump();
}

std::vector<Choice> BobBackend::choices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Choice> out;
    if (!errors_.empty()) {
        return out;
    }
    for (const bob::Profile& p : project_.profiles) {
        out.push_back({p.name, p.name});
    }
    return out;
}

std::string BobBackend::problem() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    for (const std::string& e : errors_) {
        out += (out.empty() ? "" : "; ") + e;
    }
    return out;
}

std::filesystem::path BobBackend::buildDir(const std::string& choice) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return errors_.empty() && project_.profile(choice) != nullptr ? project_.outputDir(choice) : std::filesystem::path();
}

void BobBackend::watch(const std::string& choice) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (watched_ != choice) {
        watched_ = choice;
        bump();
    }
}

void BobBackend::readTargetsNow(const std::string& /*choice*/) {
    bump();   // a run may have written the outputs the targets name
}

std::vector<TargetInfo> BobBackend::targets() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TargetInfo> out;
    if (!errors_.empty()) {
        return out;
    }
    for (const bob::Target& t : project_.targets) {
        TargetInfo info;
        info.name = t.name;
        info.type = typeOf(t.kind);
        info.kind = bob::isProgramKind(t.kind) ? "application" : "library";
        info.artifact = watched_.empty() ? std::string() : project_.outputOf(watched_, t).u8string();
        out.push_back(std::move(info));
    }
    std::stable_sort(out.begin(), out.end(), [](const TargetInfo& a, const TargetInfo& b) {
        if ((a.kind == "application") != (b.kind == "application")) {
            return a.kind == "application";
        }
        return a.name < b.name;
    });
    return out;
}

std::filesystem::path BobBackend::outputOf(const std::string& choice, const std::string& target) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const bob::Target* t = project_.target(target);
    return errors_.empty() && t != nullptr && project_.profile(choice) != nullptr ? project_.outputOf(choice, *t) : std::filesystem::path();
}

bool BobBackend::prepare(const std::string& /*choice*/, Environment& env, const std::function<void(const std::string&)>& /*say*/,
                         std::string& error) {
    bob::Project project;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        project = project_;
    }
    std::string looked;
    const std::filesystem::path bobc = bob::findBobc(project, bobToolOptions().bobRoot, looked);
    std::error_code ec;
    if (bobc.empty() || !std::filesystem::exists(bobc, ec)) {
        error = "bobc.exe was not found (looked in " + looked +
                "); set \"bobc\" in bob.json5 or the bob root in Options";
        return false;
    }
    env = currentEnvironment();
    const auto stamp = std::filesystem::last_write_time(bobc, ec);
    const std::string key = bobc.u8string() + "|" + std::to_string(ec ? 0 : stamp.time_since_epoch().count());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (key == bobcJsonKey_) {
            bobc_ = bobc;
            return true;
        }
    }
    ProcessOptions help;
    help.args = {bobc.u8string(), "--help"};
    std::vector<std::string> lines;
    std::string helpError;
    bool json = false;
    if (runAndCapture(help, lines, helpError) >= 0) {
        for (const std::string& line : lines) {
            json = json || line.find("--diagnostics=json") != std::string::npos;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    bobc_ = bobc;
    bobcJson_ = json;
    bobcJsonKey_ = key;
    return true;
}

bool BobBackend::upToDate(const bob::Project& project, const bob::Profile& profile, const bob::Target& target,
                          const std::vector<bob::BuildUnit>& order, std::size_t index, const std::set<std::string>& rebuilt,
                          bool needsDebugInfo) {
    const bob::BuildUnit& unit = order[index];
    bool exists = false;
    const auto built = modified(bob::unitOutput(project, profile, target, unit), exists);
    if (!exists) {
        return false;
    }
    if (needsDebugInfo && !hasBobDebugInfo(bob::unitOutput(project, profile, target, unit), target.linux && unit.isMain && target.kind != bob::TargetKind::Lib)) {
        return false;
    }
    if (!unit.isMain) {
        modified(bob::unitInterface(project, profile, target, unit), exists);
        if (!exists) {
            return false;
        }
    }
    bool has = false;
    if (modified(unit.unit.file, has) > built || !has) {
        return false;
    }
    if (modified(project.folder / bob::Project::kFile, has) > built) {
        return false;   // the flags may have changed
    }
    // What it imports (a program or DLL: every module before it, as it links them all).
    const bool links = unit.isMain || project.dllFor(target, unit.unit) != nullptr;
    for (std::size_t i = 0; i < index; ++i) {
        const bob::BuildUnit& before = order[i];
        const bool imported = links || std::find(unit.unit.imports.begin(), unit.unit.imports.end(), before.unit.name) != unit.unit.imports.end();
        if (!imported) {
            continue;
        }
        if (rebuilt.count(rebuiltName(target, before)) != 0) {
            return false;
        }
        if (modified(bob::unitInterface(project, profile, target, before), has) > built) {
            return false;
        }
        if (links && modified(bob::unitOutput(project, profile, target, before), has) > built) {
            return false;
        }
    }
    return true;
}

bool BobBackend::buildSteps(const std::string& choice, Action action, const std::string& target, std::vector<BuildStep>& steps,
                            std::string& error) {
    if (action == Action::Installer) {
        InstallerPlan plan;   // bob has no install step: the config's own "source" says what ships
        if (!plan.prepare(folder_, buildDir(choice), error) || !buildSteps(choice, Action::Build, "", steps, error)) {
            return false;
        }
        plan.addPackageStep(false, steps);
        return true;
    }
    bob::Project project;
    std::filesystem::path bobc;
    bool json = false;
    const bool debugging = action != Action::Clean && debugNext_.exchange(false);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!errors_.empty()) {
            for (const std::string& e : errors_) {
                error += (error.empty() ? "" : "; ") + e;
            }
            return false;
        }
        project = project_;
        bobc = bobc_;
        json = bobcJson_;
    }
    const bob::Profile* profile = project.profile(choice);
    if (profile == nullptr) {
        error = "bob.json5 has no profile '" + choice + "'";
        return false;
    }
    std::vector<const bob::Target*> targets;
    if (target.empty()) {
        for (const bob::Target& t : project.targets) {
            targets.push_back(&t);
        }
    } else if (const bob::Target* t = project.target(target)) {
        targets.push_back(t);
    } else {
        error = "bob.json5 has no target '" + target + "'";
        return false;
    }

    if (action == Action::Clean) {
        std::vector<std::filesystem::path> files;
        for (const bob::Target* t : targets) {
            std::vector<bob::BuildUnit> order;
            std::string ignored;
            if (!bob::buildOrder(project, *t, order, ignored)) {
                order = {bob::BuildUnit{bob::Unit{t->main, "", t->name, {}}, true}};   // the main output at least
            }
            for (const bob::BuildUnit& unit : order) {
                const std::vector<std::filesystem::path> written = writtenFiles(project, *profile, *t, unit);
                files.insert(files.end(), written.begin(), written.end());
            }
        }
        BuildStep step;
        step.work = [files](const std::function<void(const std::string&)>& say, std::string& failure) {
            std::size_t removed = 0;
            for (const std::filesystem::path& file : files) {
                std::error_code ec;
                if (std::filesystem::remove(file, ec)) {
                    ++removed;
                } else if (ec) {
                    failure = "can't remove " + file.u8string() + ": " + ec.message();
                    return false;
                }
            }
            say("Removed " + std::to_string(removed) + (removed == 1 ? " file." : " files."));
            return true;
        };
        steps.push_back(std::move(step));
        return true;
    }

    std::error_code ec;
    std::set<std::filesystem::path> planned;   // outputs this run already builds (a module two targets share)
    std::set<std::string> rebuilt;             // modules this run compiles
    bool saidDebug = false;
    for (const bob::Target* t : targets) {
        std::filesystem::create_directories(project.moduleDir(profile->name, *t), ec);
        if (std::string looked; t->linux && bob::findLinuxRuntime(project, bobc, looked).empty()) {
            error = "target '" + t->name + "' needs bob's runtime for Linux, libbobrt.a; looked in " + looked + " (bob.json5 \"linuxRuntime\")";
            return false;
        }
        // An EFI application or freestanding image isn't started under the debugger.
        const bool debugTarget = debugging && (!t->linux || bob::hasLinuxDebugInfo(project, bobc)) && t->kind != bob::TargetKind::Uefi && t->kind != bob::TargetKind::Freestanding;
        const auto hasG = [](const std::vector<std::string>& flags) { return std::find(flags.begin(), flags.end(), "-g") != flags.end(); };
        const bool addG = debugTarget && !hasG(profile->flags) && !hasG(t->flags);
        std::vector<bob::BuildUnit> order;
        if (!bob::buildOrder(project, *t, order, error)) {
            return false;
        }
        for (std::size_t i = 0; i < order.size(); ++i) {
            const std::filesystem::path out = bob::unitOutput(project, *profile, *t, order[i]);
            if (planned.count(out) != 0) {
                continue;
            }
            planned.insert(out);
            if (action == Action::Build && upToDate(project, *profile, *t, order, i, rebuilt, debugTarget)) {
                continue;
            }
            rebuilt.insert(rebuiltName(*t, order[i]));   // a target's main file too: another target may import it
            BuildStep step;
            step.command = bob::bobcCommand(project, bobc, *profile, *t, order[i]);
            if (addG) {
                step.command.push_back("-g");
                if (!saidDebug) {
                    saidDebug = true;
                    step.note = "bob.json5's profile '" + profile->name + "' has no -g: added for this build, to debug it";
                }
            }
            if (json) {
                step.command.push_back("--diagnostics=json");   // ranges and ranged fixes (the text parser reads an older bobc)
            }
            steps.push_back(std::move(step));
        }
    }
    return true;
}

std::unique_ptr<OutputParser> BobBackend::parser(const std::string& /*choice*/) const {
    return std::make_unique<BobOutputParser>(folder_);
}

bob::Project BobBackend::project() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return project_;
}

bool BobBackend::projectOk() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return errors_.empty();
}

std::filesystem::path BobBackend::bobc() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bobc_;
}

std::optional<bob::TargetKind> BobBackend::targetKind(const std::string& target) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const bob::Target* t = project_.target(target);
    return t != nullptr ? std::optional<bob::TargetKind>(t->kind) : std::nullopt;
}

} // namespace build
