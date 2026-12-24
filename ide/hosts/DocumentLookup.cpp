#include "DocumentLookup.h"

#include <DocumentTabs.h>

#include <newui/utils.h>
#include <paths/paths.h>

namespace codetools
{
    std::string pathKey(const std::wstring& path)
    {
        const paths::CheckedPath checked = paths::CheckedPath::check(path);
        return newui::toLowerCase(newui::normalizePath(newui::wideToUtf8(checked.target().empty() ? path : checked.target())));
    }

    bool samePath(const std::wstring& a, const std::wstring& b)
    {
        return pathKey(a) == pathKey(b);
    }

    std::size_t tabIndexOf(const CodeToolsVsix::DocumentTabs& tabs, const std::string& path)
    {
        const std::string key = pathKey(newui::utf8ToWide(path));
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            if (pathKey(tabs.pathAt(i)) == key)
            {
                return i;
            }
        }
        return static_cast<std::size_t>(-1);
    }
}
