#include "ScriptScope.h"

#include "../StateFile.h"

#include <newui/utils.h>
#include <paths/paths.h>

#include <algorithm>
#include <deque>
#include <filesystem>

namespace codetools
{
    namespace fs = std::filesystem;

    std::vector<scripting::ScriptFile> scriptModules(const std::string& script)
    {
        const fs::path own = fs::u8path(script).lexically_normal().make_preferred();
        const std::string ownName = newui::toLowerCase(own.u8string());
        std::vector<scripting::ScriptFile> modules;
        std::deque<fs::path> folders{own.parent_path()};
        std::size_t entries = 0;
        while (!folders.empty())
        {
            std::vector<fs::path> files;
            std::vector<fs::path> inside;
            std::error_code ec;
            for (fs::directory_iterator at(folders.front(), ec), end; !ec && at != end; at.increment(ec))
            {
                if (++entries > kMaxScriptFolderEntries)
                {
                    break;
                }
                std::error_code ignored;
                const fs::file_type type = at->symlink_status(ignored).type();   // a junction is neither
                const std::string name = at->path().filename().u8string();
                if (type == fs::file_type::directory && name.find('.') == std::string::npos)
                {
                    inside.push_back(at->path());
                }
                else if (type == fs::file_type::regular && newui::toLowerCase(at->path().extension().u8string()) == ".py" &&
                         newui::toLowerCase(at->path().u8string()) != ownName)
                {
                    files.push_back(at->path());
                }
            }
            folders.pop_front();
            std::sort(files.begin(), files.end());
            std::sort(inside.begin(), inside.end());
            folders.insert(folders.end(), inside.begin(), inside.end());
            for (const fs::path& file : files)
            {
                scripting::ScriptFile module{file.u8string(), {}};
                std::error_code unknown;
                const std::uintmax_t size = fs::file_size(file, unknown);
                if (!unknown && size <= kMaxScriptModuleBytes && statefile::read(file, module.text))
                {
                    modules.push_back(std::move(module));
                }
                if (modules.size() == kMaxScriptModules)
                {
                    return modules;
                }
            }
            if (entries > kMaxScriptFolderEntries)
            {
                return modules;
            }
        }
        return modules;
    }

    bool sameOnDisk(const scripting::ScriptFile& file)
    {
        std::error_code ec;
        const fs::path path = fs::u8path(file.path);
        std::string now;
        return fs::file_size(path, ec) == file.text.size() && !ec && statefile::read(path, now) && now == file.text;
    }

    bool leavesWithFolder(const scripting::ScriptHandler& handler, const std::string& scriptsFolder)
    {
        if (handler.fromMcp || handler.file.empty())
        {
            return false;
        }
        return handler.event != "folder_opened" ||
               paths::isUnder(fs::u8path(handler.file).wstring(), fs::u8path(scriptsFolder).wstring());
    }
}
