#include "Session.h"

#include "StateFile.h"

#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>
#include <json5/json5_reflect.hpp>

#include <newui/utils.h>

#include <algorithm>

JSON5_CLASS(codetools::Session, version, left, top, width, height, maximized, folder, recentFolders, newProjectLocation, mcpApprovedFolders)

namespace codetools
{
    namespace
    {
        std::string comparable(const std::string& path)
        {
            std::string text = newui::toLowerCase(std::filesystem::u8path(path).lexically_normal().make_preferred().u8string());
            while (!text.empty() && text.back() == '\\')
            {
                text.pop_back();
            }
            return text;
        }
    }

    void Session::addRecent(const std::string& path)
    {
        if (path.empty())
        {
            return;
        }
        const std::string wanted = comparable(path);
        recentFolders.erase(std::remove_if(recentFolders.begin(), recentFolders.end(),
                                           [&wanted](const std::string& known) { return comparable(known) == wanted; }),
                            recentFolders.end());
        recentFolders.insert(recentFolders.begin(), path);
        if (recentFolders.size() > kMaxRecent)
        {
            recentFolders.resize(kMaxRecent);
        }
    }

    std::filesystem::path Session::defaultPath()
    {
        const std::string folder = newui::SpecialFolders::localAppData();
        return folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder) / "codetools" / "session.json5";
    }

    Session Session::load(const std::filesystem::path& path)
    {
        std::string text;
        Session read;
        if (!statefile::read(path, text) || json5::from_string(text, read))
        {
            return Session();   // missing or unreadable: start from the defaults
        }
        return read;
    }

    bool Session::save(const std::filesystem::path& path) const
    {
        return statefile::write(path, json5::to_string(*this));
    }
}
