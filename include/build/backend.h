// What the IDE builds a folder with: the project's choices (CMake presets; bob profiles later), its targets, and the
// command lines of its runs. BuildSession runs them (process, cancel, output, problems); a Backend only says what to
// run, with what environment, and how to read the output. docs/ide-bob-plan.md section 1.
#pragma once

#include "build/diagnostics.h"
#include "build/process.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace build {

class DevEnvironmentSource;

enum class Action { Configure, Build, Rebuild, Clean, Installer };

const char* actionName(Action action);

// One entry in the IDE's preset picker.
struct Choice {
    std::string id;
    std::string displayName;

    bool operator==(const Choice& o) const { return id == o.id && displayName == o.displayName; }
};

// Something a choice builds.
struct TargetInfo {
    std::string name;
    std::string type;       // executable, static library, ...
    std::string kind;       // application, library, test, tool, input
    std::string artifact;   // the built file, absolute (outputOf); empty for none

    bool operator==(const TargetInfo& o) const { return name == o.name && type == o.type && kind == o.kind && artifact == o.artifact; }
};

// One step of a run: a child process (`command`), or work done in the IDE's process (`work`: bob's Clean deletes
// files); `note` goes to the output first, and `warning` to the problems too. A run stops at the first step that fails.
struct BuildStep {
    std::string note;
    std::string warning;
    std::vector<std::string> command;
    std::function<std::unique_ptr<OutputParser>()> parser;   // what reads the command's output; empty: the backend's
    std::function<bool(const std::function<void(const std::string&)>& say, std::string& error)> work;
    // The last changes to `command`, by what the steps before it made. False, with `error`: the step fails.
    std::function<bool(std::vector<std::string>& command, std::string& error)> ready;
};

// What the editors need while the project is built on a host (docs/remote-host-plan.md, RH-5).
struct HostEditing {
    std::filesystem::path database;   // the folder here with a compile_commands.json for them; empty: none yet
    std::uint64_t revision = 0;       // changes with what is in it, or in the headers it names
    std::string note;                 // for the user
};

// Thread-safe: the session calls it from the UI thread, the MCP pipe and its worker.
class Backend {
public:
    virtual ~Backend() = default;

    virtual std::string kind() const = 0;   // "cmake"; "bob" (B-2)
    virtual std::filesystem::path folder() const = 0;
    // The host it builds on (docs/remote-host-plan.md, RH-3); empty: this computer. On a host, artifacts are the host's paths.
    virtual std::string host() const { return {}; }
    virtual std::unique_ptr<Runner> runner() const { return std::make_unique<LocalRunner>(); }
    // Ends what prepare() or another of the calls below waits for. The run ends by itself after that.
    virtual void cancel() {}
    // Reads the project files again (CMakePresets.json, ...).
    virtual void reload() = 0;
    // Visible choices, in picker order.
    virtual std::vector<Choice> choices() const = 0;
    // Why choices() is empty, when it is (bob.json5's errors); "" otherwise.
    virtual std::string problem() const { return {}; }
    // A choice's build folder ("" when it has none).
    virtual std::filesystem::path buildDir(const std::string& choice) const = 0;

    // Targets are those of one choice, the watched one. watch clears them when the choice changes; refreshTargets reads
    // them again in the background; readTargetsNow reads them for `choice` on the calling thread (after a run), kept
    // only if it is still the watched one.
    virtual void watch(const std::string& choice) = 0;
    virtual void refreshTargets() = 0;
    virtual void readTargetsNow(const std::string& choice) = 0;
    // The watched choice's targets: applications first, then by name. Empty before they are known.
    virtual std::vector<TargetInfo> targets() const = 0;
    // The file a target builds, for Run and Debug ("" when unknown).
    virtual std::filesystem::path outputOf(const std::string& choice, const std::string& target) const = 0;
    virtual HostEditing editing() const { return {}; }
    // Changes whenever choices(), targets() or editing() may have.
    virtual std::uint64_t version() const = 0;

    // A run, on the session's worker thread, in this order. prepare: the environment the run's tools need (false, with
    // `error`, when it cannot be had); `say` adds a line to the output.
    virtual bool prepare(const std::string& choice, Environment& env, const std::function<void(const std::string&)>& say,
                         std::string& error) = 0;
    // A build has to configure first (CMake: not configured yet; bob: never).
    virtual bool needsConfigure(const std::string& choice) const = 0;
    // Also makes the build folder ready for it. Empty: nothing to configure (bob).
    virtual std::vector<std::string> configureCommand(const std::string& choice) = 0;
    // The steps of an action (Build, Rebuild, Clean or Installer; target "" = all), in order; none when there is nothing
    // to do. Installer builds everything, then makes the MSI (build/installer.h).
    // False, with `error`, when it can't be planned (bob: a module that can't be found, an import cycle).
    virtual bool buildSteps(const std::string& choice, Action action, const std::string& target, std::vector<BuildStep>& steps,
                            std::string& error) = 0;
    // What reads the problems in its tools' output.
    virtual std::unique_ptr<OutputParser> parser(const std::string& choice) const = 0;
};

// The backend for a folder; null when nothing in it is recognised. devEnv: the VS environment CMake's Ninja presets
// need (null: one of the backend's own, not kept between folders).
std::shared_ptr<Backend> detectBackend(const std::filesystem::path& folder, std::shared_ptr<DevEnvironmentSource> devEnv = nullptr);

} // namespace build
