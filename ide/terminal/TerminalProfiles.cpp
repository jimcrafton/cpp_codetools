#include "TerminalProfiles.h"

#include "Shell.h"

#include <newui/utils.h>

#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <memory>

namespace codetools
{
    namespace
    {
        const std::vector<TerminalProfile>& ours()
        {
            using Kind = TerminalProfile::Kind;
            static const std::vector<TerminalProfile> kOurs = {
                {"PowerShell", Kind::PowerShell, ""},
                {"Command Prompt", Kind::CommandPrompt, ""},
                {"Developer PowerShell", Kind::DeveloperPowerShell, ""},
            };
            return kOurs;
        }

        std::string trimmed(const std::string& text)
        {
            const std::size_t first = text.find_first_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
        }

        bool sameName(const std::string& a, const std::string& b)
        {
            return newui::toLowerCase(a) == newui::toLowerCase(b);
        }

        std::vector<std::string> splitCommandLine(const std::string& command)
        {
            struct LocalFreer
            {
                void operator()(wchar_t** list) const { ::LocalFree(list); }
            };
            std::vector<std::string> out;
            if (command.empty())
            {
                return out;   // CommandLineToArgvW would answer this program
            }
            int count = 0;
            const std::unique_ptr<wchar_t*[], LocalFreer> list(::CommandLineToArgvW(newui::utf8ToWide(command).c_str(), &count));
            for (int i = 0; list && i < count; ++i)
            {
                out.push_back(newui::wideToUtf8(list[static_cast<std::size_t>(i)]));
            }
            return out;
        }
    }

    std::vector<TerminalProfile> terminalProfiles(const std::string& setting)
    {
        std::vector<TerminalProfile> out;
        const auto add = [&out](TerminalProfile profile) {
            for (const TerminalProfile& there : out)
            {
                if (sameName(there.name, profile.name))
                {
                    return;
                }
            }
            out.push_back(std::move(profile));
        };
        for (std::size_t at = 0; at <= setting.size();)
        {
            const std::size_t end = setting.find(';', at);
            const std::string entry = setting.substr(at, end == std::string::npos ? end : end - at);
            at = end == std::string::npos ? setting.size() + 1 : end + 1;
            const std::size_t equals = entry.find('=');
            const std::string name = trimmed(entry.substr(0, equals));
            if (equals != std::string::npos)
            {
                const std::string command = trimmed(entry.substr(equals + 1));
                if (!name.empty() && !command.empty())
                {
                    add({name, TerminalProfile::Kind::Custom, command});
                }
                continue;
            }
            for (const TerminalProfile& known : ours())
            {
                if (sameName(known.name, name))
                {
                    add(known);
                }
            }
        }
        return out.empty() ? ours() : out;
    }

    std::vector<std::string> profileCommand(const TerminalProfile& profile, const build::Environment& env)
    {
        if (profile.kind == TerminalProfile::Kind::PowerShell || profile.kind == TerminalProfile::Kind::DeveloperPowerShell)
        {
            return shellCommand(env);
        }
        std::vector<std::string> args =
            profile.kind == TerminalProfile::Kind::CommandPrompt ? std::vector<std::string>{"cmd"} : splitCommandLine(profile.command);
        if (args.empty())
        {
            return {};
        }
        if (!std::filesystem::u8path(args[0]).is_absolute())
        {
            const std::filesystem::path program = build::findOnPath(args[0], env);
            if (program.empty())
            {
                return {};
            }
            args[0] = program.u8string();
        }
        return args;
    }
}
