#pragma once

#include <build/presets.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // Whether a build tells the truth about where a program spends its time, and the CMake preset that makes one that does. No UI.

    // A profile of a Debug build, or of one without a build type (CMake gives it no flags at all), misleads.
    bool optimizedConfiguration(const std::string& configuration);
    // bobc's flags: the last -O counts. Without one nothing is known, and nothing is said.
    bool optimizedFlags(const std::vector<std::string>& flags);
    // The PDB the program was linked with is there, or one of its name beside it. A path on another computer is not followed.
    bool hasPdb(const std::filesystem::path& program);
    // What to know when reading the profile; empty: nothing.
    std::string profileNote(bool optimized, bool symbols);

    struct ProfilingPreset
    {
        std::string id;            // of the choice (build::BuildChoice)
        std::string displayName;
    };
    // A choice there already that is optimized and has symbols, for the same generator as `choice`: the one addProfilingPreset() made for it,
    // else the first.
    std::optional<ProfilingPreset> findProfilingPreset(const build::Presets& presets, const std::string& choice);
    // One can be made from `choice`: it is in a preset file, so another can inherit it.
    bool canAddProfilingPreset(const build::Presets& presets, const std::string& choice);
    // Adds a preset that inherits `choice` (Release with symbols, a build folder of its own) to the folder's CMakeUserPresets.json. What is
    // in the file stays as it is written. Nothing, and why, when it can't: the file is then as it was.
    std::optional<ProfilingPreset> addProfilingPreset(const build::Presets& presets, const std::string& choice, std::string& error);
}
