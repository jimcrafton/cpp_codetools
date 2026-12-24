#pragma once

// Finding a file among the open tabs.

#include <cstddef>
#include <string>

namespace CodeToolsVsix
{
    class DocumentTabs;
}

namespace codetools
{
    // One key per file (case, separators, "." and ".." ignored, links on local drives resolved). Reads link targets without
    // opening anything through them, and never touches a share.
    std::string pathKey(const std::wstring& path);
    bool samePath(const std::wstring& a, const std::wstring& b);
    // The tab showing `path`; -1 when there is none.
    std::size_t tabIndexOf(const CodeToolsVsix::DocumentTabs& tabs, const std::string& path);
}
