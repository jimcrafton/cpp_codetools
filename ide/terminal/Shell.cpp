#include "Shell.h"

#include <claudepanel/sidecar_host.h>

#include <string.h>

#include <string_view>

namespace codetools
{
    namespace
    {
        bool startsWithNoCase(const std::string& name, std::string_view prefix)
        {
            return name.size() >= prefix.size() && ::_strnicmp(name.c_str(), prefix.data(), prefix.size()) == 0;
        }

        bool isCredential(const std::string& name)
        {
            using Host = claudepanel::SidecarHost;
            for (std::string_view variable : Host::kCredentialVariables)
            {
                if (name.size() == variable.size() && startsWithNoCase(name, variable))
                {
                    return true;
                }
            }
            for (std::string_view prefix : Host::kCredentialPrefixes)
            {
                if (startsWithNoCase(name, prefix))
                {
                    return true;
                }
            }
            return false;
        }
    }

    build::Environment shellEnvironment(build::Environment env)
    {
        for (auto it = env.begin(); it != env.end();)
        {
            it = isCredential(it->first) ? env.erase(it) : std::next(it);
        }
        return env;
    }

    std::vector<std::string> shellCommand(const build::Environment& env)
    {
        for (const char* name : {"pwsh", "powershell"})
        {
            const std::filesystem::path shell = build::findOnPath(name, env);
            if (!shell.empty())
            {
                return {shell.u8string(), "-NoLogo"};
            }
        }
        return {};
    }

    PtyOptions powerShellRun(const std::string& command, build::Environment env)
    {
        PtyOptions options;
        options.args = shellCommand(env);
        if (!options.args.empty())
        {
            // -Command alone turns every code but 0 into 1. SetShouldExit, not exit: that drops a table PowerShell has not printed
            // yet. The empty line keeps a ` at the command's end from joining the next one to it.
            options.args.insert(options.args.end(), {"-NoProfile", "-Command",
                                                     command + "\n\n$codetoolsOk = $?\n"
                                                               "if ($null -ne $LASTEXITCODE) { $host.SetShouldExit($LASTEXITCODE) } "
                                                               "elseif ($codetoolsOk) { $host.SetShouldExit(0) } else { $host.SetShouldExit(1) }"});
        }
        options.env = std::move(env);
        return options;
    }

    PtyOptions commandPromptRun(const std::string& command, build::Environment env)
    {
        PtyOptions options;
        const std::filesystem::path shell = build::findOnPath("cmd", env);
        if (!shell.empty())
        {
            options.args = {shell.u8string()};
            options.rawCommandLine = build::quoteArgument(shell.u8string()) + " /d /v:off /s /c \"" + command + "\"";
        }
        env["NoDefaultCurrentDirectoryInExePath"] = "1";
        options.env = std::move(env);
        return options;
    }
}
