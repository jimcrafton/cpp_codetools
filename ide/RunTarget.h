#pragma once

#include "Workspace.h"

#include <build/process.h>
#include <build/session.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // What F5 and Ctrl+F5 start, worked out from the build's targets and the target's launch settings. No UI.

    // The executable `selected` names; with "" (all targets) the only application, or the only executable. Else nothing, and
    // why in `error`.
    std::optional<build::TargetInfo> pickRunTarget(const std::vector<build::TargetInfo>& targets, const std::string& selected, std::string& error);

    struct LaunchPlan
    {
        std::filesystem::path exe;
        std::string args;                        // as typed: the program splits them itself
        std::filesystem::path cwd;
        std::optional<build::Environment> env;   // empty: the IDE's own
    };

    // The settings come from .codetools\, which a cloned repository can ship: a program or working folder that is neither on
    // this computer nor in the opened folder is refused before anything looks at it. Nothing, and why, when it cannot start.
    std::optional<LaunchPlan> makeLaunchPlan(const build::TargetInfo& target, const LaunchSettings& settings,
                                             const std::filesystem::path& folder, std::string& error);

    // Why the settings cannot be used; empty when they can.
    std::string checkLaunchSettings(const LaunchSettings& settings, const std::filesystem::path& folder);

    // `base` with each "NAME=value" put in: %OTHER% in a value is base's, and an empty value removes the variable.
    build::Environment withOverrides(const build::Environment& base, const std::vector<std::string>& entries);
}
