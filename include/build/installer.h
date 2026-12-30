// Build Installer: what the backends share to turn a built project into an MSI. winstaller.exe
// (https://github.com/jimcrafton/winstaller) makes it from the folder's installer.json5; the IDE never installs it.
#pragma once

#include "build/backend.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace build {

// The config's name, in the opened folder.
inline constexpr const char* kInstallerConfig = "installer.json5";

// What the project says about itself, for every clone of it: { installer: "deploy/installer.json5" }. It goes into git.
inline constexpr const char* kProjectFile = ".codetools/project.json5";

// The folder's installer settings, which may not exist yet: where kProjectFile says, else kInstallerConfig in the folder. Empty, with
// `error`, when kProjectFile can't be read or names a place checkInstallerPlace refuses.
std::filesystem::path installerConfigFile(const std::filesystem::path& folder, std::string& error);
// Why a path from the folder can't be the installer settings' place; "" when it can.
std::string checkInstallerPlace(const std::filesystem::path& folder, const std::string& place);
// Writes it in kProjectFile, whose other keys and comments stay.
bool setInstallerPlace(const std::filesystem::path& folder, const std::string& place, std::string& error);

// The IDE's option for winstaller.exe (empty: found by itself). Process-wide, like setBobToolOptions().
void setWinstallerOption(const std::filesystem::path& exe);

// `named` when it is not empty, else beside this program (ownFolder), else on env's PATH. Empty, with `error`, when
// there is none.
std::filesystem::path findWinstaller(const std::filesystem::path& named, const std::filesystem::path& ownFolder,
                                     const Environment& env, std::string& error);

// Where a choice's installer is made: "installer" in its build folder.
struct InstallerFiles {
    std::filesystem::path stage;   // the collected files. The IDE's own: emptied by every run, never a folder of the user's
    std::filesystem::path msi;     // named after the opened folder
    std::filesystem::path version; // the build's own version, if its install() rules write one (kBuildVersion)
};
InstallerFiles installerFiles(const std::filesystem::path& folder, const std::filesystem::path& buildDir);

// Building an installer for `folder`, planned before anything is built. Made by a backend for one buildSteps() call.
class InstallerPlan {
public:
    // False, with `error`, when there is no config, no winstaller.exe or no build folder.
    bool prepare(const std::filesystem::path& folder, const std::filesystem::path& buildDir, std::string& error);

    // Empties the stage, runs `collect` (which fills it), and checks that something arrived. installRule: the line to
    // suggest when nothing did.
    void addCollectSteps(std::vector<std::string> collect, const std::string& installRule, std::vector<BuildStep>& steps) const;
    // Makes the MSI, from the stage or from the config's own "source".
    void addPackageStep(bool fromStage, std::vector<BuildStep>& steps) const;

    const InstallerFiles& files() const { return files_; }

private:
    std::filesystem::path folder_;
    std::filesystem::path config_;
    std::filesystem::path winstaller_;
    InstallerFiles files_;
};

// Reads `winstaller --json`: one object per line. Its config errors have a place in the config.
class WinstallerOutputParser : public OutputParser {
public:
    // Relative paths are resolved against folder (winstaller runs there).
    explicit WinstallerOutputParser(std::filesystem::path folder);

    std::vector<Diagnostic> feed(const std::string& line) override;
    std::vector<Diagnostic> finish() override { return {}; }
    std::optional<std::string> shown(const std::string& line) const override;

private:
    std::filesystem::path folder_;
};

} // namespace build
