// The CMake backend: CMakePresets.json (build::Presets), configure and cmake --build, and the targets of the watched
// preset from the File API reply (read on a thread of its own: a big project's reply takes a few hundred ms).
#pragma once

#include "build/backend.h"
#include "build/devenv.h"
#include "build/directories.h"
#include "build/presets.h"

#include <cmakemodel/model.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace build {

// The File API's targets as the picker has them: applications first, then by name. buildDir: what relative artifacts start from.
std::vector<TargetInfo> targetsOf(const cmakemodel::Model& model, const std::filesystem::path& buildDir);
// Of a choice: its build preset's configuration, else its configure preset's CMAKE_BUILD_TYPE, else Debug.
std::string configurationOf(const Presets& presets, const std::string& choice);

class CMakeBackend : public Backend {
public:
    static constexpr const char* kKind = "cmake";

    // Reads the presets. devEnv null: a source of its own, with no disk cache.
    CMakeBackend(std::filesystem::path folder, std::shared_ptr<DevEnvironmentSource> devEnv);
    ~CMakeBackend() override;
    CMakeBackend(const CMakeBackend&) = delete;
    CMakeBackend& operator=(const CMakeBackend&) = delete;

    std::string kind() const override { return kKind; }
    std::filesystem::path folder() const override { return folder_; }
    void reload() override;
    std::vector<Choice> choices() const override;
    std::filesystem::path buildDir(const std::string& choice) const override;
    void watch(const std::string& choice) override;
    void refreshTargets() override;
    void readTargetsNow(const std::string& choice) override;
    std::vector<TargetInfo> targets() const override;
    std::filesystem::path outputOf(const std::string& choice, const std::string& target) const override;
    std::uint64_t version() const override { return version_.load(); }
    bool prepare(const std::string& choice, Environment& env, const std::function<void(const std::string&)>& say,
                 std::string& error) override;
    bool needsConfigure(const std::string& choice) const override;
    std::vector<std::string> configureCommand(const std::string& choice) override;
    bool buildSteps(const std::string& choice, Action action, const std::string& target, std::vector<BuildStep>& steps,
                    std::string& error) override;
    // Build, Rebuild and Clean's one command: cmake --build.
    std::vector<std::string> buildCommand(const std::string& choice, Action action, const std::string& target);
    std::unique_ptr<OutputParser> parser(const std::string& choice) const override;

    // Only CMake has these.
    Presets presets() const;
    // The File API model the targets came from (null before a configure); replaced, never changed, by later reads.
    std::shared_ptr<const cmakemodel::Model> model() const;
    // The cmake.exe the runs use, once known (after the first run started).
    std::filesystem::path cmakeExe() const;

private:
    // The presets a choice names (call with mutex_ held).
    ConfigurePreset configureOf(const std::string& choice) const;
    std::optional<BuildPreset> buildPresetOf(const std::string& choice) const;
    void loaderMain();
    void bump() { ++version_; }

    const std::filesystem::path folder_;
    const std::shared_ptr<DevEnvironmentSource> devEnv_;
    mutable std::mutex mutex_;
    std::atomic<std::uint64_t> version_{1};
    Presets presets_;
    std::string watched_;
    std::vector<TargetInfo> targets_;
    std::shared_ptr<const cmakemodel::Model> model_;
    std::uint64_t targetReads_ = 0;   // reads started; a read stores its result only if none started later has stored
    std::uint64_t targetsFrom_ = 0;   // the read targets_ came from
    std::optional<Environment> env_;
    Directories envFolders_;          // the user's folders env_ was made with
    std::filesystem::path cmake_;
    std::condition_variable loaderWake_;
    std::optional<std::string> loaderWanted_;
    bool loaderStop_ = false;
    std::thread loader_;   // last: started once the rest is ready
};

} // namespace build
