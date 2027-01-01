#pragma once

#include "Workspace.h"

#include <build/process.h>
#include <build/session.h>

#include <filesystem>
#include <functional>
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

    // The same for a program that was built on a host, as paths there.
    struct HostPlan
    {
        std::string exe;
        std::vector<std::string> args;
        std::string cwd;
        build::Environment env;   // on top of the host's own
    };

    // `root`: where it is built there. `source`: `folder` there. The settings and the host's answer are not trusted: a program outside `root`, or a
    // working folder outside the project, is refused.
    std::optional<HostPlan> makeHostPlan(const build::TargetInfo& target, const LaunchSettings& settings, const std::filesystem::path& folder,
                                         const std::string& root, const std::string& source, std::string& error);

    // What Start Debugging... opens with for a target: the product selected in the Products tab, else the Build panel's target.
    struct LaunchPrefill
    {
        std::string target;
        std::filesystem::path exe;
        std::string args;
        std::filesystem::path cwd;      // absolute; empty: the exe's folder
        std::vector<std::string> env;   // the settings' entries; the dialog has no field for them, so `source` names them
        bool built = false;
        std::string source;             // where this came from, for the dialog
    };

    // `product`: "" for none; `selected`: "" for all targets. Nothing when neither is a program that can be debugged: the last
    // launch then. Settings that makeLaunchPlan would refuse are left out, and `source` says why.
    std::optional<LaunchPrefill> prefillLaunch(const std::vector<build::TargetInfo>& targets, const std::string& product, const std::string& selected,
                                               const std::function<LaunchSettings(const std::string&)>& settingsOf, const std::filesystem::path& folder);

    // A working folder typed in that dialog as the settings keep it: as it was when it is the same folder, relative when it is in
    // `folder`.
    std::string settingsFolder(const std::filesystem::path& cwd, const std::string& previous, const std::filesystem::path& folder);

    // Why the settings cannot be used; empty when they can.
    std::string checkLaunchSettings(const LaunchSettings& settings, const std::filesystem::path& folder);

    // As a program for Windows would split what was typed (CommandLineToArgvW).
    std::vector<std::string> splitArguments(const std::string& args);

    // `base` with each "NAME=value" put in: %OTHER% in a value is base's, and an empty value removes the variable.
    build::Environment withOverrides(const build::Environment& base, const std::vector<std::string>& entries);
}
