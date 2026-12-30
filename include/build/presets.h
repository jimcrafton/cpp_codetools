// CMakePresets.json + CMakeUserPresets.json: the configure and build presets a folder offers, with `inherits`,
// `include` and `condition` applied and the binaryDir macros expanded. Only what the IDE needs to run
// `cmake --preset` / `cmake --build --preset` and to find the build folder; cmake itself reads the rest.
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace build {

struct ConfigurePreset {
    std::string name;
    std::string displayName;   // name when the file has none
    std::string generator;
    std::filesystem::path binaryDir;   // absolute; empty when no preset in the chain sets one
    std::map<std::string, std::string> cacheVariables;   // plain string/bool values only
    std::string hostBinaryDir;         // the same on the host the presets were read for (PresetHost); "" for none
    bool hidden = false;
    bool enabled = true;   // its `condition` holds on this machine (or that host)
    bool user = false;     // from CMakeUserPresets.json
    bool builtIn = false;  // the IDE's default for a folder without presets: configured with -S/-B/-G, not --preset

    // Ninja generators need the compiler's environment (vcvars); Visual Studio ones find it themselves.
    bool needsDevEnvironment() const;
    // Only the Ninja and Makefile generators write compile_commands.json; an explicit OFF in the preset turns it off.
    bool writesCompileCommands() const;
};

struct BuildPreset {
    std::string name;
    std::string displayName;
    std::string configurePreset;
    std::string configuration;
    std::vector<std::string> targets;
    bool hidden = false;
    bool enabled = true;
    bool user = false;
};

// One choice in the IDE's preset picker: a build preset, or a configure preset that no build preset uses
// (built with `cmake --build <binaryDir>`).
struct BuildChoice {
    std::string id;            // the build preset's name, or the configure preset's name
    std::string displayName;
    std::string configurePreset;
    std::string buildPreset;   // empty: build the configure preset's binaryDir
};

struct Presets {
    std::filesystem::path sourceDir;
    std::vector<ConfigurePreset> configure;   // file order, CMakePresets.json first
    std::vector<BuildPreset> build;
    std::vector<std::string> errors;          // what could not be read (the rest still loads)

    const ConfigurePreset* findConfigure(const std::string& name) const;
    const BuildPreset* findBuild(const std::string& name) const;
    // Visible, enabled choices: each build preset, then each configure preset with no build preset.
    std::vector<BuildChoice> choices() const;
    std::optional<BuildChoice> choice(const std::string& id) const;
};

// Another computer, for which the presets are read: the conditions and the binaryDir are as cmake has them there.
struct PresetHost {
    std::string system;      // ${hostSystemName}: "Linux", "Darwin"
    std::string sourceDir;   // the folder there, absolute
    std::map<std::string, std::string> env;   // what is known of its environment; $env{} of another one stays as it is
};

// Reads the folder's preset files. A folder with a CMakeLists.txt and no preset files gets the built-in
// default-debug and default-release (Ninja, ${sourceDir}/out/build/<name>). Otherwise no files: empty lists.
Presets loadPresets(const std::filesystem::path& sourceDir, const PresetHost* host = nullptr);

// Expands ${sourceDir}, ${sourceParentDir}, ${sourceDirName}, ${presetName}, ${generator}, ${hostSystemName},
// ${fileDir}, ${dollar}, ${pathListSep}, $env{X} and $penv{X}. Unknown macros are left as they are.
std::string expandMacros(const std::string& text, const std::filesystem::path& sourceDir, const std::string& presetName,
                         const std::string& generator, const std::filesystem::path& fileDir);

// "/a//b/./c/../d" is "/a/b/d". For a path on a host: std::filesystem has only this computer's.
std::string normalPosixPath(const std::string& path);

} // namespace build
