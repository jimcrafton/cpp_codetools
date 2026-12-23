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
}
