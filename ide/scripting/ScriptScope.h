#pragma once

#include <scripting/idehosts.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace codetools
{
    // How far one allowed script reaches: the files beside it that it can import, and the event handlers it leaves behind
    // (docs/ide-mcp-security.md, "Scripts").

    // What scriptModules() records; what is beyond it cannot be imported.
    constexpr std::size_t kMaxScriptModules = 500;
    constexpr std::size_t kMaxScriptFolderEntries = 20000;     // files and folders looked at
    constexpr std::uintmax_t kMaxScriptModuleBytes = 1u << 20;   // of one file

    // The other .py files in the script's folder and its subfolders, with their texts, the nearest first. Not in folders with a
    // "." in the name, which no import can name, nor behind links.
    std::vector<scripting::ScriptFile> scriptModules(const std::string& script);
    // Whether the file on disk still has that text.
    bool sameOnDisk(const scripting::ScriptFile& file);

    // Whether the handler goes when another folder opens: one of a script file does, except for folder_opened, and that too when
    // the file is in the old folder's `scriptsFolder`. The console's stay, and run_script's go when their run ends.
    bool leavesWithFolder(const scripting::ScriptHandler& handler, const std::string& scriptsFolder);
}
