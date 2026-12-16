#include "McpPolicy.h"

#include <paths/paths.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <set>
#include <vector>

namespace codetools
{
    namespace
    {
        using mcp::PolicyLevel;

        const std::set<std::string>& readOnlyTools()
        {
            static const std::set<std::string> tools{"ide_status",   "list_documents", "read_document", "list_commands",
                                                     "read_output",  "build_presets",  "build_status",  "build_output",
                                                     "list_problems", "cmake_target"};
            return tools;
        }

        const std::set<std::string>& standardTools()
        {
            static const std::set<std::string> tools{"open_folder",      "open_document",       "edit_document",    "save_document",
                                                     "close_document",   "run_command",         "build_select",     "build_configure",
                                                     "build_run",        "build_cancel",        "cmake_add_source", "cmake_remove_source",
                                                     "cmake_add_link",   "cmake_remove_link"};
            return tools;
        }

        // debug_* tools that start, run or change the debuggee or its breakpoints.
        const std::set<std::string>& standardDebugTools()
        {
            static const std::set<std::string> tools{"debug_launch",        "debug_attach",         "debug_open_dump",
                                                     "debug_stop",          "debug_continue",       "debug_step_over",
                                                     "debug_step_into",     "debug_step_out",       "debug_run_to",
                                                     "debug_break",         "debug_set_breakpoint", "debug_set_data_breakpoint",
                                                     "debug_remove_breakpoint"};
            return tools;
        }
    }

    mcp::PolicyLevel McpPolicy::levelOf(const std::string& tool)
    {
        if (readOnlyTools().count(tool) != 0)
        {
            return PolicyLevel::ReadOnly;
        }
        if (standardTools().count(tool) != 0 || standardDebugTools().count(tool) != 0)
        {
            return PolicyLevel::Standard;
        }
        if (tool.rfind("debug_", 0) == 0)
        {
            return PolicyLevel::ReadOnly;
        }
        return PolicyLevel::Full;
    }

    std::string McpPolicy::refusal(const std::string& tool, mcp::PolicyLevel current)
    {
        return tool + " needs the " + mcp::policyName(levelOf(tool)) + " MCP policy (now " + mcp::policyName(current) +
               "); the user sets it in settings.json5: { mcp: { policy: \"standard\" } }";
    }

    bool McpPolicy::allowsCommand(bool safeForMcp, mcp::PolicyLevel current)
    {
        return current == PolicyLevel::Full || (current == PolicyLevel::Standard && safeForMcp);
    }

    bool McpPolicy::asksFirst(const std::string& tool)
    {
        static const std::set<std::string> tools{"open_folder",      "edit_document",       "save_document", "cmake_add_source",
                                                 "cmake_remove_source", "cmake_add_link", "cmake_remove_link", "close_document",
                                                 "debug_attach", "debug_open_dump", "debug_launch"};
        return tools.count(tool) != 0;
    }

    bool McpPolicy::resolvesUnder(const std::string& path, const std::string& folder)
    {
        if (path.empty() || folder.empty())
        {
            return false;
        }
        // CheckedPath reads link targets without following them, so a link to a share is never opened here.
        const paths::CheckedPath file = paths::CheckedPath::check(std::filesystem::u8path(path).wstring());
        const paths::CheckedPath root = paths::CheckedPath::check(std::filesystem::u8path(folder).wstring());
        const auto onDisk = [](paths::PathKind kind) {
            return kind == paths::PathKind::LocalDrive || kind == paths::PathKind::RemoteDrive || kind == paths::PathKind::Unc;
        };
        if (!onDisk(file.kind()) || !onDisk(root.kind()))
        {
            return false;
        }
        return isUnder(std::filesystem::path(file.target()).u8string(), std::filesystem::path(root.target()).u8string());
    }

    bool McpPolicy::dumpNeedsNoQuestion(const std::string& dump, const std::vector<std::string>& launchRoots)
    {
        if (!paths::CheckedPath::check(std::filesystem::u8path(dump).wstring()).isLocal())
        {
            return false;   // a mapped drive or a share, wherever the folder is: opening it reaches that host
        }
        return std::any_of(launchRoots.begin(), launchRoots.end(), [&dump](const std::string& root) { return resolvesUnder(dump, root); });
    }

    bool McpPolicy::isUnder(const std::string& path, const std::string& folder)
    {
        const auto key = [](const std::string& p) {
            std::wstring text = std::filesystem::u8path(p).lexically_normal().generic_wstring();
            std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
            while (text.size() > 1 && text.back() == L'/' && text[text.size() - 2] != L':')   // keep "c:/"
            {
                text.pop_back();
            }
            return text;
        };
        if (path.empty() || folder.empty())
        {
            return false;
        }
        const std::wstring inner = key(path);
        const std::wstring outer = key(folder);
        if (!std::filesystem::path(inner).is_absolute() || !std::filesystem::path(outer).is_absolute())
        {
            return false;
        }
        return inner == outer || (inner.size() > outer.size() && inner.compare(0, outer.size(), outer) == 0 &&
                                  (outer.back() == L'/' || inner[outer.size()] == L'/'));
    }
}
