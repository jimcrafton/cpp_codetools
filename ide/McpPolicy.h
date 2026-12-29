#pragma once

#include <mcp/policy.h>

#include <string>
#include <vector>

namespace codetools
{
    // Which of the IDE's MCP tools each policy level allows (docs/ide-mcp-security.md §3). Std-only, so it is unit-tested.
    struct McpPolicy
    {
        // The lowest level that may call `tool`. debug_* tools: launching, run control and breakpoints need standard here even
        // where cppdebug's own table says read-only (it means "no memory writes"); cppdebug's levels apply on top. Unknown: full.
        static mcp::PolicyLevel levelOf(const std::string& tool);
        static bool allows(const std::string& tool, mcp::PolicyLevel current) { return levelOf(tool) <= current; }
        // Why a call is refused, and where the user changes the level.
        static std::string refusal(const std::string& tool, mcp::PolicyLevel current);

        // run_command: standard runs only commands marked safe for MCP; full runs any.
        static bool allowsCommand(bool safeForMcp, mcp::PolicyLevel current);

        // Tools that may need the user's answer first (§2), below full: open_folder (unless open or approved), a file change
        // or read outside the open folder (unless approved), debug_attach (always), debug_open_dump outside the launch
        // roots, close_document discarding edits that did not come from MCP, what alwaysAsks and what mayQuestion.
        static bool asksFirst(const std::string& tool);
        // Asked about on every call, at every level: a script or a command can do anything the user can, and a new project is
        // written outside the open folder, takes over the window and has CMake run on it; a commit is history others share, and runs hooks. (A command the user always allows is
        // not: McpController::commandApproved.)
        static bool alwaysAsks(const std::string& tool)
        {
            return tool == "run_script" || tool == "new_project" || tool == "terminal_run" || tool == "git_commit";
        }
        // What it plans can have a question of its own (a download), which is the user's to answer at every level.
        static bool mayQuestion(const std::string& tool) { return tool == "add_target"; }
        static bool asksUser(mcp::PolicyLevel current) { return current < mcp::PolicyLevel::Full; }
        // `path` is `folder` or inside it. Lexical: ".." is resolved, case and separators ignored, links are not followed.
        static bool isUnder(const std::string& path, const std::string& folder);
        // isUnder on where both really lead (paths::CheckedPath: links read, never followed onto a network). False when
        // either is not a filesystem path (a device, URL or relative path) or a link can't be read.
        static bool resolvesUnder(const std::string& path, const std::string& folder);
        // debug_open_dump opens `dump` without asking: it is on a local drive and under a launch root.
        static bool dumpNeedsNoQuestion(const std::string& dump, const std::vector<std::string>& launchRoots);
    };
}
