// Which commands terminal_run may run without asking (docs/ide-mcp-security.md, "Commands"), and how one is shown to the
// user who is asked. A command matches an "Always allow" entry only when it is a plain one, a program and its arguments with
// nothing in it that a shell reads as more, and its words are the entry's. It then runs without a shell, so nothing can read
// it differently from here.
#pragma once

#include <build/process.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // A command the user always allows in a folder.
    struct AllowedCommand
    {
        std::string profile;   // TerminalProfile::name
        std::string command;

        bool operator==(const AllowedCommand& o) const { return profile == o.profile && command == o.command; }
    };

    // The words of a plain command: ASCII letters, digits and - _ . / \ : = + * only, separated by blanks; a word may be in
    // double quotes, whole. nullopt for anything else, for a word that names a network path or a URL, and for a program that
    // is itself a shell or script host, a shell's built-in command or an alias.
    std::optional<std::vector<std::string>> plainCommand(const std::string& command);

    // Both are plain, in the same profile, with the same words.
    bool sameCommand(const AllowedCommand& a, const AllowedCommand& b);

    // The .exe a plain command's first word names: a path (from `folder` when relative), or a name on env's PATH. Never one that
    // is just in the folder. Empty when there is none, when it is another kind of file, or when it is not on this computer.
    std::filesystem::path programOf(const std::string& word, const std::filesystem::path& folder, const build::Environment& env);

    // It names a \\server path (either slash), as far as can be seen: opening one sends that computer the user's sign-in.
    bool namesNetworkPath(const std::string& command);

    // For the user to read: characters that show as nothing, as a blank or as a look-alike of a quote or dash become <U+XXXX>.
    std::string shownCommand(const std::string& command);
}
