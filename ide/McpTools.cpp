#include "McpTools.h"

namespace codetools
{
    namespace
    {
        mcp::ToolInfo tool(std::string name, std::string description, std::vector<mcp::ParamInfo> params = {}, std::vector<std::string> required = {})
        {
            return {std::move(name), std::move(description), std::move(params), std::move(required)};
        }

        std::vector<mcp::ToolInfo> cmakeTools()
        {
            const mcp::ParamInfo kTarget{"target", "string", "Target name (see build_presets or cmake_target)."};
            const mcp::ParamInfo kDryRun{"dryRun", "boolean", "Only show what would change (default false)."};
            const mcp::ParamInfo kConfigure{"configure", "boolean",
                                            "After the edit, configure the selected preset, which saves open documents first (default true)."};
            const mcp::ParamInfo path{"path", "string", "The source file: absolute, or relative to the project's source folder."};
            const mcp::ParamInfo item{"item", "string", "What target_link_libraries takes: a target or library name."};
            return {
                {"cmake_target",
                 "A target as CMake reports it for the selected preset (after a configure): where it is declared, its sources and "
                 "links, each with the CMake file and line that lists it.",
                 {kTarget},
                 {"target"}},
                {"cmake_add_source",
                 "Adds a source file to a target's CMake file: next to its other sources, in their layout (or the PRIVATE section "
                 "of target_sources, or the set() of the variable it uses). Refuses what it can't edit safely (file(GLOB), targets "
                 "made in a foreach or function) and says why. An open CMake file gets one undoable edit.",
                 {kTarget, path, kDryRun, kConfigure},
                 {"target", "path"}},
                {"cmake_remove_source", "Removes a source file from a target's CMake file (wherever it is listed literally).",
                 {kTarget, path, kDryRun, kConfigure},
                 {"target", "path"}},
                {"cmake_add_link",
                 "Adds a library to a target's target_link_libraries (the matching scope section, or a new call after the "
                 "target's other target_* commands).",
                 {kTarget, item, {"scope", "string", "private (default), public or interface."}, kDryRun, kConfigure},
                 {"target", "item"}},
                {"cmake_remove_link", "Removes a library from a target's target_link_libraries calls.",
                 {kTarget, item, kDryRun, kConfigure},
                 {"target", "item"}},
            };
        }
    }

    std::vector<mcp::ToolInfo> ideTools()
    {
        const mcp::ParamInfo path{"path", "string", "Absolute file path."};
        std::vector<mcp::ToolInfo> result{
            tool("ide_status", "The open folder, the open documents (the active one first), the debugger state, the connected MCP clients."),
            tool("open_folder", "Opens a folder in the explorer. Unless the folder is already open or approved, the user is asked first "
                                "and this waits up to a minute for the answer.",
                 {{"path", "string", "Absolute folder path."}}, {"path"}),
            tool("list_documents", "The open documents: path, whether active, whether they have unsaved edits."),
            tool("open_document", "Opens a file in a tab (or selects its tab), optionally at a line.",
                 {path, {"line", "integer", "1-based line to show."}, {"column", "integer", "1-based column."}}, {"path"}),
            tool("read_document", "A document's text as the editor holds it, unsaved edits included; opens it if needed.",
                 {path, {"startLine", "integer", "First line (default 1)."}, {"endLine", "integer", "Last line (default: the end)."},
                  {"numbered", "boolean", "Prefix each line with its number and a tab."}},
                 {"path"}),
            tool("edit_document",
                 "Changes a document in its editor as one undoable edit (not saved). Either oldText (must occur exactly once, unless "
                 "replaceAll) or a range line/column..endLine/endColumn (end exclusive; equal start and end inserts).",
                 {path, {"newText", "string", "The replacement text."}, {"oldText", "string", "Exact text to replace."},
                  {"replaceAll", "boolean", "Replace every occurrence of oldText."}, {"line", "integer", "Range start line."},
                  {"column", "integer", "Range start column."}, {"endLine", "integer", "Range end line."}, {"endColumn", "integer", "Range end column."}},
                 {"path", "newText"}),
            tool("save_document", "Saves a document (default: the active one).", {{"path", "string", "Absolute file path (optional)."}}),
            tool("close_document", "Closes a document's tab.",
                 {path, {"discard", "boolean", "Close even with unsaved edits (they are lost)."}}, {"path"}),
            tool("list_commands", "Every IDE command id (what the menus and keys run), whether it is enabled now and whether this "
                                  "client's policy allows running it."),
            tool("run_command", "Runs an IDE command by id (list_commands). Commands that open a dialog wait for the user.",
                 {{"id", "string", "Command id, e.g. view.output."}}, {"id"}),
            tool("read_output", "The end of the Output panel.", {{"maxChars", "integer", "How much (default 20000)."}}),
            tool("build_presets", "The open folder's CMake presets the IDE can build (CMakePresets.json / CMakeUserPresets.json, or "
                                  "built-in Ninja Debug/Release when it has none), the selected one, and its targets (listed after a configure)."),
            tool("build_select", "Selects the preset and/or the target builds use (from build_presets).",
                 {{"preset", "string", "Preset id."}, {"target", "string", "Target name, or \"all\"."}}),
            tool("build_configure", "Runs CMake configure for the selected preset (saves open documents first).",
                 {{"preset", "string", "Select this preset first."}, {"wait", "boolean", "Wait for the end (default true)."},
                  {"timeoutSeconds", "integer", "How long to wait (default 600)."}}),
            tool("build_run", "Builds the selected preset (configures first when needed; saves open documents first). Returns the result "
                              "and the first problems when it waits.",
                 {{"preset", "string", "Select this preset first."}, {"target", "string", "One target, or \"all\" (default: the selected target)."},
                  {"action", "string", "build (default), rebuild or clean."}, {"wait", "boolean", "Wait for the end (default true)."},
                  {"timeoutSeconds", "integer", "How long to wait (default 600)."}}),
            tool("build_cancel", "Cancels the running configure or build (kills its whole process tree)."),
            tool("build_status", "Whether a build is running, and the last result.",
                 {{"waitSeconds", "integer", "Wait up to this long for a running build to end (default 0)."}}),
            tool("build_output", "Lines of the current (or last) configure/build output.",
                 {{"maxLines", "integer", "At most this many lines, from the end (default 200)."}}),
            tool("list_problems", "The errors and warnings of the last configure/build: file, line, column, code, message.",
                 {{"maxResults", "integer", "At most this many (default 200)."}, {"includeNotes", "boolean", "Also the compiler's notes."}}),
        };
        for (mcp::ToolInfo& t : cmakeTools())
        {
            result.push_back(std::move(t));
        }
        return result;
    }
}
