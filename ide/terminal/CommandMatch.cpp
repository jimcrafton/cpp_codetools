#include "CommandMatch.h"

#include <paths/paths.h>

#include <newui/utils.h>

#include <cstdint>
#include <cstdio>
#include <set>
#include <string_view>
#include <system_error>

namespace codetools
{
    namespace
    {
        bool isPlain(char c)
        {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   std::string_view("-_./\\:=+*").find(c) != std::string_view::npos;
        }

        bool isBlank(char c)
        {
            return c == ' ' || c == '\t';
        }

        // Shells and script hosts read their arguments as another command. The rest mean something else to cmd or PowerShell
        // than a program on PATH that has the name.
        bool isTaken(const std::string& program)
        {
            static const std::set<std::string> names{
                "powershell", "powershell_ise", "pwsh", "cmd", "command", "bash", "sh", "zsh", "dash", "fish", "wsl", "wt", "conhost",
                "openconsole", "wscript", "cscript", "mshta", "rundll32", "regsvr32", "forfiles", "wmic", "msiexec", "runas", "sudo",
                "assoc", "break", "call", "cd", "chdir", "cls", "color", "copy", "date", "del", "dir", "echo", "endlocal", "erase",
                "exit", "for", "ftype", "goto", "if", "md", "mkdir", "mklink", "move", "path", "pause", "popd", "prompt", "pushd", "rd",
                "rem", "ren", "rename", "rmdir", "set", "setlocal", "shift", "start", "time", "title", "type", "ver", "verify", "vol",
                "cat", "clear", "compare", "cp", "curl", "diff", "fc", "group", "history", "kill", "ls", "man", "measure", "more",
                "mount", "mv", "ps", "pwd", "r", "rm", "sc", "select", "sleep", "sort", "tee", "trace", "wget", "where", "write"};
            std::string name = newui::toLowerCase(program.substr(program.find_last_of("/\\") + 1));
            if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0)
            {
                name.erase(name.size() - 4);
            }
            return names.count(name) != 0;
        }

        // PowerShell takes any start of -EncodedCommand; no program is worth allowing one for.
        bool isEncodedCommand(const std::string& word)
        {
            const std::string name = newui::toLowerCase(word);
            const std::string option = "encodedcommand";
            return name.size() >= 4 && (name[0] == '-' || name[0] == '/') && option.compare(0, name.size() - 1, name, 1) == 0;
        }

        bool isOther(char32_t c)
        {
            struct Range
            {
                char32_t first;
                char32_t last;
            };
            static constexpr Range kRanges[] = {
                {0x0000, 0x001F}, {0x007F, 0x00A0}, {0x00AD, 0x00AD}, {0x034F, 0x034F}, {0x061C, 0x061C}, {0x115F, 0x1160},
                {0x1680, 0x1680}, {0x17B4, 0x17B5}, {0x180B, 0x180F}, {0x2000, 0x206F}, {0x2212, 0x2212}, {0x2800, 0x2800},
                {0x3000, 0x3000}, {0x3164, 0x3164}, {0xD800, 0xF8FF}, {0xFE00, 0xFE0F}, {0xFEFF, 0xFEFF}, {0xFF01, 0xFF5E},
                {0xFFA0, 0xFFA0}, {0xFFF0, 0xFFFF}, {0xE0000, 0x10FFFF}};
            for (const Range& range : kRanges)
            {
                if (c >= range.first && c <= range.last)
                {
                    return true;
                }
            }
            return false;
        }
    }

    std::optional<std::vector<std::string>> plainCommand(const std::string& command)
    {
        std::vector<std::string> words;
        std::size_t at = 0;
        while (true)
        {
            while (at < command.size() && isBlank(command[at]))
            {
                ++at;
            }
            if (at == command.size())
            {
                break;
            }
            const bool quoted = command[at] == '"';
            at += quoted ? 1 : 0;
            std::string word;
            while (at < command.size() && (isPlain(command[at]) || (quoted && command[at] == ' ')))
            {
                word += command[at++];
            }
            if (quoted)
            {
                // A backslash before the closing quote would make it part of the word.
                if (at == command.size() || command[at] != '"' || word.empty() || word.back() == '\\')
                {
                    return std::nullopt;
                }
                ++at;
            }
            if (at < command.size() && !isBlank(command[at]))
            {
                return std::nullopt;
            }
            if (word.find("\\\\") != std::string::npos || word.find("//") != std::string::npos || word.find("\\/") != std::string::npos ||
                word.find("/\\") != std::string::npos || isEncodedCommand(word))
            {
                return std::nullopt;
            }
            words.push_back(std::move(word));
        }
        if (words.empty() || words[0].find('*') != std::string::npos || isTaken(words[0]))
        {
            return std::nullopt;
        }
        return words;
    }

    bool sameCommand(const AllowedCommand& a, const AllowedCommand& b)
    {
        if (a.profile != b.profile)
        {
            return false;
        }
        const std::optional<std::vector<std::string>> words = plainCommand(a.command);
        return words && words == plainCommand(b.command);
    }

    std::filesystem::path programOf(const std::string& word, const std::filesystem::path& folder, const build::Environment& env)
    {
        std::filesystem::path program = std::filesystem::u8path(word);
        if (word.find_first_of("/\\:") != std::string::npos)
        {
            if (!program.is_absolute())
            {
                if (program.has_root_path())
                {
                    return {};   // "C:tool" and "\tool" depend on where some drive is
                }
                program = folder / program;
            }
            if (!program.has_extension())
            {
                program += ".exe";
            }
        }
        else
        {
            program = build::findOnPath(word, env);
        }
        program = program.lexically_normal().make_preferred();
        if (!program.is_absolute() || newui::toLowerCase(program.extension().u8string()) != ".exe" ||
            !paths::CheckedPath::check(program.wstring()).isLocal())
        {
            return {};
        }
        std::error_code ignored;
        return std::filesystem::is_regular_file(program, ignored) ? program : std::filesystem::path();
    }

    bool namesNetworkPath(const std::string& command)
    {
        const auto slash = [&command](std::size_t at) { return at < command.size() && (command[at] == '\\' || command[at] == '/'); };
        for (std::size_t i = 0; i < command.size(); ++i)
        {
            // Not "https://", and not a doubled one inside a path.
            const char before = i == 0 ? ' ' : command[i - 1];
            const bool starts = i == 0 || std::string_view(" \t\r\n\"'=(,;@|&<>`").find(before) != std::string_view::npos;
            if (starts && slash(i) && slash(i + 1) && i + 2 < command.size() && !isBlank(command[i + 2]))
            {
                return true;
            }
        }
        return false;
    }

    std::string shownCommand(const std::string& command)
    {
        std::string out;
        for (std::size_t at = 0; at < command.size();)
        {
            const unsigned char lead = static_cast<unsigned char>(command[at]);
            const std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            char32_t c = lead < 0x80 ? lead : lead & (0x7Fu >> length);
            bool valid = lead < 0x80 || (lead >= 0xC2 && lead < 0xF5 && at + length <= command.size());
            for (std::size_t i = 1; valid && i < length; ++i)
            {
                const unsigned char next = static_cast<unsigned char>(command[at + i]);
                valid = (next & 0xC0u) == 0x80u;
                c = (c << 6) | (next & 0x3Fu);
            }
            if (valid && !isOther(c))
            {
                out.append(command, at, length);
            }
            else
            {
                char code[16];
                std::snprintf(code, sizeof(code), valid ? "<U+%04X>" : "<byte %02X>", static_cast<unsigned>(valid ? c : lead));
                out += code;
            }
            at += valid ? length : 1;
        }
        return out;
    }
}
