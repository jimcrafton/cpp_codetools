#include "Session.h"

#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>
#include <json5/json5_reflect.hpp>

#include <newui/utils.h>

JSON5_CLASS(newui::DockState::Area, size, collapsed)
JSON5_CLASS(newui::DockState::PanelState, id, collapsed, userHidden, floating, floatX, floatY, bodyHeight)
JSON5_CLASS(newui::DockState, areas, panels, selected)
JSON5_CLASS(codetools::McpApprovals, mcpApprovedFolders, mcpApprovedFiles, mcpApprovedDumps, mcpApprovedReads)
JSON5_CLASS_INHERIT(codetools::Session, codetools::McpApprovals, left, top, width, height, maximized, folder, docks, debugExe, debugArgs,
                    debugCwd, debugSymbols, buildPreset, buildTarget)

namespace codetools
{
    std::filesystem::path Session::defaultPath()
    {
        const std::string folder = newui::SpecialFolders::localAppData();
        return folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder) / "codetools" / "session.json5";
    }

    Session Session::load(const std::filesystem::path& path)
    {
        Session session;
        std::error_code ec;
        if (path.empty() || !std::filesystem::exists(path, ec))
        {
            return session;
        }
        Session read;
        if (json5::from_file(path.u8string(), read))
        {
            return session;   // unreadable: start from the defaults
        }
        return read;
    }

    bool Session::save(const std::filesystem::path& path) const
    {
        if (path.empty())
        {
            return false;
        }
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        return json5::to_file(path.u8string(), *this);
    }
}
