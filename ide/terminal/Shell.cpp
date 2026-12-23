#include "Shell.h"

#include <claudepanel/sidecar_host.h>

#include <string.h>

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

        // How many bytes at the end of text are the start of a UTF-8 character whose rest has not come yet.
        std::size_t unfinishedBytes(const std::string& text)
        {
            for (std::size_t back = 1; back <= 3 && back <= text.size(); ++back)
            {
                const unsigned char c = static_cast<unsigned char>(text[text.size() - back]);
                if ((c & 0xC0) == 0x80)
                {
                    continue;   // a continuation byte: its lead is further back
                }
                const std::size_t length = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
                return length > back ? back : 0;
            }
            return 0;
        }

        std::string visible(std::string_view line)
        {
            std::string out;
            for (char c : line)
            {
                const unsigned char byte = static_cast<unsigned char>(c);
                if (byte < 0x20 && c != '\t')
                {
                    out += "\xE2\x90";   // U+2400 + byte, the control pictures
                    out += static_cast<char>(0x80 + byte);
                }
                else
                {
                    out += c;
                }
            }
            return out;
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

    std::vector<std::string> RawLines::take(std::string_view bytes, bool drained)
    {
        pending_ += bytes;
        std::vector<std::string> lines;
        std::size_t start = 0;
        for (std::size_t end = pending_.find('\n'); end != std::string::npos; end = pending_.find('\n', start))
        {
            std::string_view line = std::string_view(pending_).substr(start, end - start);
            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }
            lines.push_back(visible(line));
            start = end + 1;
        }
        pending_.erase(0, start);
        if (drained)
        {
            const std::size_t whole = pending_.size() - unfinishedBytes(pending_);
            if (whole > 0)
            {
                lines.push_back(visible(std::string_view(pending_).substr(0, whole)));
                pending_.erase(0, whole);
            }
        }
        return lines;
    }
}
