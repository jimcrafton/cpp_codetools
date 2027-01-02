#include "mcp/path_arguments.h"

#include <paths/paths.h>

#include <filesystem>

namespace mcp {

const std::vector<PathArgument>& pathArguments() {
    static const std::vector<PathArgument> table{
        {"open_folder", "path"},        {"open_document", "path"},       {"read_document", "path"},
        {"edit_document", "path"},      {"format_document", "path"},     {"save_document", "path"},       {"close_document", "path"},
        {"cmake_add_source", "path"},   {"cmake_remove_source", "path"}, {"debug_open_dump", "path"},
        {"debug_launch", "exe"},        {"debug_launch", "cwd"},         {"debug_source", "file"},
        {"debug_set_breakpoint", "file"}, {"debug_run_to", "file"},
        {"designer_state", "path"},     {"designer_classes", "path"},    {"designer_edit", "path"},
        {"designer_wire", "path"},      {"designer_create_controller", "path"}, {"designer_create_controller", "header"},
        {"diagram_edit", "path"},       {"run_script", "path"},
        {"find_references", "path"},    {"rename_symbol", "path"},
        {"git_diff", "path"},           {"git_log", "path"},             {"git_blame", "path"},
        {"profile_report", "profile"},
        {"new_file", "path"},           {"add_target", "folder"},        {"new_project", "folder"},
    };
    return table;
}

bool namesAPath(const std::string& argument) {
    return argument == "path" || argument == "exe" || argument == "cwd" || argument == "file" || argument == "folder" ||
           argument == "header";
}

bool isPathArgument(const std::string& tool, const std::string& argument) {
    for (const PathArgument& a : pathArguments()) {
        if (tool == a.tool && argument == a.argument) {
            return true;
        }
    }
    return false;
}

std::string pathRefusal(paths::PathKind kind) {
    switch (kind) {
    case paths::PathKind::Unc:
        return "is on a network share: opening it would send your Windows sign-in to that host";
    case paths::PathKind::RemoteDrive:
        return "is on a network drive: opening it would send your Windows sign-in to that host";
    case paths::PathKind::Device:
        return "is a device path, or leads through a link whose target can't be read";
    case paths::PathKind::Url:
        return "is a URL, not a file";
    default:
        return {};
    }
}

std::string refusePathArguments(const std::string& tool, const json5::value& args, PolicyLevel level, bool dumpsAsk) {
    if (level == PolicyLevel::Full) {
        return {};
    }
    for (const PathArgument& a : pathArguments()) {
        if (tool != a.tool) {
            continue;
        }
        const json5::value v = jget(args, a.argument);
        if (!v.is_string()) {
            continue;
        }
        const std::string text = v.get_c_str();
        std::wstring wide;
        try {
            wide = std::filesystem::u8path(text).wstring();
        } catch (const std::exception&) {
            return tool + ": " + a.argument + " is not valid UTF-8";
        }
        const paths::CheckedPath checked = paths::CheckedPath::check(wide);
        const std::string reason = pathRefusal(checked.kind());
        if (reason.empty() || (dumpsAsk && tool == "debug_open_dump")) {
            continue;
        }
        return tool + ": " + a.argument + " '" + text + "' " + reason +
               ". Below the full MCP policy only paths on local drives are allowed.";
    }
    return {};
}

} // namespace mcp
