#include "RunTarget.h"

#include <build/presets.h>
#include <newui/utils.h>
#include <paths/paths.h>
#include <remote/process.h>
#include <remote/work.h>

#include <algorithm>
#include <memory>

#include <Windows.h>
#include <shellapi.h>

namespace codetools
{
    namespace
    {
        // On this computer, or in the folder the user opened.
        bool allowedPath(const std::filesystem::path& path, const std::filesystem::path& folder)
        {
            const paths::CheckedPath checked = paths::CheckedPath::check(path.wstring());
            return checked.isLocal() || paths::isUnder(checked, paths::CheckedPath::check(folder.wstring()));
        }

        std::filesystem::path workingFolder(const std::string& cwd, const std::filesystem::path& folder)
        {
            return (folder / std::filesystem::u8path(cwd)).lexically_normal();
        }

        // %NAME% in value, from env; an unknown one stays as it is.
        std::string expand(const std::string& value, const build::Environment& env)
        {
            std::string out;
            std::size_t at = 0;
            while (at < value.size())
            {
                const std::size_t open = value.find('%', at);
                const std::size_t close = open == std::string::npos ? std::string::npos : value.find('%', open + 1);
                if (close == std::string::npos)
                {
                    break;
                }
                out += value.substr(at, open - at);
                const auto found = env.find(value.substr(open + 1, close - open - 1));
                if (found != env.end())
                {
                    out += found->second;
                    at = close + 1;
                }
                else
                {
                    out += value.substr(open, close - open);   // the second '%' may open another name
                    at = close;
                }
            }
            return out + (at < value.size() ? value.substr(at) : std::string());
        }
    }

    std::optional<build::TargetInfo> pickRunTarget(const std::vector<build::TargetInfo>& targets, const std::string& selected, std::string& error)
    {
        // A bob uefi target runs under QEMU (RunController).
        const auto runnable = [](const build::TargetInfo& t) { return (t.type == "executable" || t.type == "EFI application") && !t.artifact.empty(); };
        if (!selected.empty() && selected != "all")
        {
            const auto found = std::find_if(targets.begin(), targets.end(), [&selected](const build::TargetInfo& t) { return t.name == selected; });
            if (found == targets.end())
            {
                error = "the target " + selected + " is not in this preset";
                return std::nullopt;
            }
            if (!runnable(*found))
            {
                error = selected + " is not a program; pick one in the Build panel's target list";
                return std::nullopt;
            }
            return *found;
        }
        std::vector<build::TargetInfo> programs;
        std::vector<build::TargetInfo> applications;
        for (const build::TargetInfo& target : targets)
        {
            if (runnable(target))
            {
                programs.push_back(target);
                if (target.kind == "application")
                {
                    applications.push_back(target);
                }
            }
        }
        const std::vector<build::TargetInfo>& choice = applications.empty() ? programs : applications;
        if (choice.size() == 1)
        {
            return choice.front();
        }
        error = choice.empty() ? "this project builds no program to start" : "several programs to start; pick one in the Build panel's target list";
        return std::nullopt;
    }

    std::vector<std::string> splitArguments(const std::string& args)
    {
        int count = 0;
        const std::unique_ptr<LPWSTR, decltype(&::LocalFree)> split(::CommandLineToArgvW((L"x " + newui::utf8ToWide(args)).c_str(), &count), &::LocalFree);
        std::vector<std::string> out;
        for (int i = 1; split && i < count; ++i)
        {
            out.push_back(newui::wideToUtf8(split.get()[i]));
        }
        return out;
    }

    build::Environment withOverrides(const build::Environment& base, const std::vector<std::string>& entries)
    {
        build::Environment env = base;
        for (const std::string& entry : entries)
        {
            const std::size_t equals = entry.find('=');
            if (equals == std::string::npos || equals == 0)
            {
                continue;
            }
            const std::string name = entry.substr(0, equals);
            const std::string value = expand(entry.substr(equals + 1), base);
            if (value.empty())
            {
                env.erase(name);
            }
            else
            {
                env[name] = value;
            }
        }
        return env;
    }

    std::string checkLaunchSettings(const LaunchSettings& settings, const std::filesystem::path& folder)
    {
        for (const std::string& entry : settings.env)
        {
            if (entry.find('=') == std::string::npos || entry.front() == '=')
            {
                return "Not NAME=value: " + entry;
            }
        }
        if (settings.cwd.empty())
        {
            return {};
        }
        const std::filesystem::path cwd = workingFolder(settings.cwd, folder);
        if (!allowedPath(cwd, folder))
        {
            return "The working folder is not on this computer: " + settings.cwd;
        }
        std::error_code ec;
        return std::filesystem::is_directory(cwd, ec) ? std::string() : "No such folder: " + cwd.u8string();
    }

    std::optional<LaunchPrefill> prefillLaunch(const std::vector<build::TargetInfo>& targets, const std::string& product, const std::string& selected,
                                               const std::function<LaunchSettings(const std::string&)>& settingsOf, const std::filesystem::path& folder)
    {
        const auto program = [&](const std::string& name) -> const build::TargetInfo* {
            for (const build::TargetInfo& target : targets)
            {
                if (!name.empty() && target.name == name && target.type == "executable" && !target.artifact.empty() &&
                    allowedPath(std::filesystem::u8path(target.artifact), folder))
                {
                    return &target;
                }
            }
            return nullptr;
        };
        const build::TargetInfo* target = program(product);
        const bool fromProducts = target != nullptr;
        if (target == nullptr)
        {
            target = program(selected);
        }
        if (target == nullptr)
        {
            return std::nullopt;
        }
        LaunchPrefill out;
        out.target = target->name;
        out.exe = std::filesystem::u8path(target->artifact).make_preferred();
        std::error_code ec;
        out.built = std::filesystem::is_regular_file(out.exe, ec);
        out.source = (fromProducts ? "From the Products tab: " : "From the Build panel's target: ") + out.target;
        const LaunchSettings settings = settingsOf(out.target);
        const std::string problem = checkLaunchSettings(settings, folder);
        if (!problem.empty())
        {
            out.source += ". Its launch settings are left out: " + problem;
            return out;
        }
        out.args = settings.args;
        out.cwd = settings.cwd.empty() ? std::filesystem::path() : workingFolder(settings.cwd, folder);
        out.env = settings.env;
        std::string names;
        for (const std::string& entry : settings.env)
        {
            names += (names.empty() ? "" : ", ") + entry.substr(0, entry.find('='));
        }
        out.source += names.empty() ? "" : ", with its environment (" + names + ")";
        return out;
    }

    std::string settingsFolder(const std::filesystem::path& cwd, const std::string& previous, const std::filesystem::path& folder)
    {
        if (cwd.empty())
        {
            return {};
        }
        const std::filesystem::path full = cwd.lexically_normal();
        if (!previous.empty() && full == workingFolder(previous, folder))
        {
            return previous;
        }
        const std::filesystem::path relative = full.lexically_relative(folder.lexically_normal());
        const bool inside = !relative.empty() && *relative.begin() != "..";
        return (inside ? relative : full).generic_u8string();
    }

    std::optional<LaunchPlan> makeLaunchPlan(const build::TargetInfo& target, const LaunchSettings& settings,
                                             const std::filesystem::path& folder, std::string& error)
    {
        LaunchPlan plan;
        plan.exe = std::filesystem::u8path(target.artifact).make_preferred();
        if (!allowedPath(plan.exe, folder))
        {
            error = plan.exe.u8string() + " is not on this computer";
            return std::nullopt;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(plan.exe, ec))
        {
            error = plan.exe.u8string() + " does not exist";
            return std::nullopt;
        }
        error = checkLaunchSettings(settings, folder);
        if (!error.empty())
        {
            return std::nullopt;
        }
        plan.args = settings.args;
        plan.cwd = settings.cwd.empty() ? plan.exe.parent_path() : workingFolder(settings.cwd, folder);
        if (!settings.env.empty())
        {
            plan.env = withOverrides(build::currentEnvironment(), settings.env);
        }
        return plan;
    }

    std::optional<HostPlan> makeHostPlan(const build::TargetInfo& target, const LaunchSettings& settings, const std::filesystem::path& folder,
                                         const std::string& work, std::string& error)
    {
        HostPlan plan;
        plan.exe = build::normalPosixPath(target.artifact);
        if (plan.exe.rfind(work + "/", 0) != 0)
        {
            error = target.artifact + " is not in the project's work folder on the host";
            return std::nullopt;
        }
        for (const std::string& entry : settings.env)
        {
            if (entry.find('=') == std::string::npos || entry.front() == '=')
            {
                error = "Not NAME=value: " + entry;
                return std::nullopt;
            }
        }
        plan.cwd = plan.exe.substr(0, plan.exe.rfind('/'));
        if (!settings.cwd.empty())
        {
            plan.cwd = remote::PathMap(folder, work + "/" + remote::kSourceArea).toRemote(workingFolder(settings.cwd, folder));
            if (plan.cwd.empty())
            {
                error = "The working folder is not in the project, so the host doesn't have it: " + settings.cwd;
                return std::nullopt;
            }
        }
        plan.args = splitArguments(settings.args);
        plan.env = withOverrides({}, settings.env);
        return plan;
    }
}
