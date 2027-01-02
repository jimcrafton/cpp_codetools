// The bob backend (docs/ide-bob-plan.md, B-2): bob.json5 (build/bobproject.h) gives the profiles (the choices) and
// targets; a build of a target runs one bobc per module it imports, in import order, then its main file. Nothing to
// configure. Modules and programs whose outputs are newer than their sources and imports are skipped on Build.
#pragma once

#include "build/backend.h"
#include "build/bobproject.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <set>

namespace build {

// The IDE's options for bob: where bob is built (its bobc), and QEMU and OVMF for uefi runs. Process-wide; the IDE sets
// them from its settings, and a backend reads them when it runs.
struct BobToolOptions {
    std::filesystem::path bobRoot;
    std::filesystem::path qemu;
    std::filesystem::path ovmf;
};
void setBobToolOptions(const BobToolOptions& options);
BobToolOptions bobToolOptions();

class BobBackend : public Backend {
public:
    static constexpr const char* kKind = "bob";

    explicit BobBackend(std::filesystem::path folder);

    std::string kind() const override { return kKind; }
    std::filesystem::path folder() const override { return folder_; }
    void reload() override;
    std::vector<Choice> choices() const override;
    std::string problem() const override;
    std::filesystem::path buildDir(const std::string& choice) const override;
    void watch(const std::string& choice) override;
    void refreshTargets() override {}
    void readTargetsNow(const std::string& choice) override;
    std::vector<TargetInfo> targets() const override;
    std::filesystem::path outputOf(const std::string& choice, const std::string& target) const override;
    std::uint64_t version() const override { return version_.load(); }
    bool prepare(const std::string& choice, Environment& env, const std::function<void(const std::string&)>& say,
                 std::string& error) override;
    bool needsConfigure(const std::string&) const override { return false; }
    std::vector<std::string> configureCommand(const std::string&) override { return {}; }
    bool buildSteps(const std::string& choice, Action action, const std::string& target, std::vector<BuildStep>& steps,
                    std::string& error) override;
    std::unique_ptr<OutputParser> parser(const std::string& choice) const override;

    // Only bob has these.
    // The next Build is for debugging: every unit gets -g, said in the output when the profile has none, and one built
    // without debug information is built again.
    void debugNextBuild(bool debug) { debugNext_ = debug; }
    bob::Project project() const;
    bool projectOk() const;
    // The bobc the runs use, once known (after the first run started).
    std::filesystem::path bobc() const;
    // A target's kind (exe, uefi, ...), when bob.json5 has it.
    std::optional<bob::TargetKind> targetKind(const std::string& target) const;

private:
    // Whether a unit's output is newer than everything it is built from (call with nothing locked).
    static bool upToDate(const bob::Project& project, const bob::Profile& profile, const bob::Target& target,
                         const std::vector<bob::BuildUnit>& order, std::size_t index, const std::set<std::string>& rebuilt,
                         bool needsDebugInfo);
    void bump() { ++version_; }

    const std::filesystem::path folder_;
    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> version_{1};
    std::atomic<bool> debugNext_{false};
    bob::Project project_;
    std::vector<std::string> errors_;
    std::string watched_;
    std::filesystem::path bobc_;
    // Whether bobc_ takes --diagnostics=json (its --help says so; an older one doesn't), and for which bobc and stamp.
    bool bobcJson_ = false;
    std::string bobcJsonKey_;
};

// Whether a file bobc wrote was built with -g: an image names its PDB, a module's .lib holds CodeView sections.
// linuxProgram: a whole one, not a module. bob's runtime may have debug information of its own in it, so the debuggers' script is looked for.
bool hasBobDebugInfo(const std::filesystem::path& file, bool linuxProgram = false);

} // namespace build
