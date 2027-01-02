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
                                                     "read_output",  "usage_report", "build_presets",  "build_status",  "build_output",
                                                     "list_problems", "cmake_target", "designer_state", "designer_classes",
                                                     "class_find", "class_info", "class_relations", "find_references", "workspace_symbols", "search_files", "script_status",
                                                     "project_templates", "terminal_output",
                                                     "git_status", "git_diff", "git_log", "git_blame", "profile_list", "profile_report"};
            return tools;
        }

        const std::set<std::string>& standardTools()
        {
            static const std::set<std::string> tools{"open_folder",      "open_document",       "edit_document",    "format_document", "save_document",
                                                     "close_document",   "run_command",         "build_select",     "build_configure",
                                                     "build_run",        "build_cancel",        "cmake_add_source", "cmake_remove_source",
                                                     "cmake_add_link",   "cmake_remove_link", "designer_edit", "designer_wire",
                                                     "designer_create_controller", "class_edit", "diagram_edit", "rename_symbol",
                                                     "run_script", "script_cancel", "new_file", "add_target", "new_project",
                                                     "terminal_run", "terminal_cancel", "git_commit",
                                                     "profile_start", "profile_stop"};
            return tools;
        }

        // debug_* tools that start, run or change the debuggee or its breakpoints.
        const std::set<std::string>& standardDebugTools()
        {
            static const std::set<std::string> tools{"debug_launch",        "debug_attach",         "debug_open_dump",
                                                     "debug_stop",          "debug_continue",       "debug_step_over",
                                                     "debug_step_into",     "debug_step_out",       "debug_run_to",
                                                     "debug_break",         "debug_set_breakpoint", "debug_set_data_breakpoint",
                                                     "debug_remove_breakpoint", "debug_enable_breakpoint"};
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
        static const std::set<std::string> tools{"open_folder",      "edit_document",       "format_document", "save_document", "cmake_add_source",
                                                 "designer_edit", "designer_wire", "designer_create_controller", "diagram_edit",
                                                 "cmake_remove_source", "cmake_add_link", "cmake_remove_link", "close_document",
                                                 "debug_attach", "debug_open_dump", "debug_launch", "read_document", "open_document",
                                                 "debug_source", "find_references", "rename_symbol", "run_script", "add_target", "new_project", "terminal_run", "git_commit"};
        return tools.count(tool) != 0;
    }

    bool McpPolicy::resolvesUnder(const std::string& path, const std::string& folder)
    {
        if (path.empty() || folder.empty())
        {
            return false;
        }
        // CheckedPath reads link targets without following them, so a link to a share is never opened here.
        return paths::isUnder(paths::CheckedPath::check(std::filesystem::u8path(path).wstring()),
                              paths::CheckedPath::check(std::filesystem::u8path(folder).wstring()));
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
        return paths::isUnder(std::filesystem::u8path(path).wstring(), std::filesystem::u8path(folder).wstring());
    }
}
