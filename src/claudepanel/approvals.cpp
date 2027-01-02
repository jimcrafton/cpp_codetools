#include <claudepanel/approvals.h>

#include <algorithm>

namespace claudepanel {

namespace {

bool among(const std::string& tool, std::initializer_list<const char*> names) {
    return std::any_of(names.begin(), names.end(), [&tool](const char* name) { return tool == name; });
}

} // namespace

std::string Approvals::ideTool(const std::string& tool) {
    const std::string prefix = kIdePrefix;
    return tool.rfind(prefix, 0) == 0 ? tool.substr(prefix.size()) : std::string();
}

Approvals::Decision Approvals::decide(const Request& request) {
    const std::string tool = ideTool(request.tool);
    if (request.outsideFolder &&
        (among(request.tool, {"Read", "Grep", "Glob"}) || among(tool, {"read_document", "open_document", "debug_source"}))) {
        return {Rule::AskEachTime, {}, {}};   // a file outside the open folder (§5b), whatever reads it
    }
    if (tool.empty()) {
        return {Rule::Deny, {}, "This IDE does not let Claude use " + request.tool + "."};
    }
    // Reads; edits applied live (one undo step each); and the tools the IDE's own bar asks about when it must.
    if (among(tool, {"ide_status", "list_documents", "read_document", "open_document", "list_commands", "read_output", "usage_report",
                     "build_presets", "build_status", "build_output", "list_problems", "cmake_target", "build_cancel",
                     "edit_document", "format_document", "save_document", "cmake_add_source", "cmake_remove_source", "cmake_add_link",
                     "cmake_remove_link", "open_folder", "close_document", "debug_attach", "debug_open_dump",
                     "debug_status", "debug_wait", "debug_stack", "debug_locals", "debug_children", "debug_evaluate",
                     "debug_threads", "debug_modules", "debug_registers", "debug_source", "debug_disassemble",
                     "debug_read_memory", "debug_list_breakpoints", "debug_output", "debug_select_frame",
                     "debug_select_thread", "designer_state", "designer_classes", "designer_edit", "designer_wire",
                     "designer_create_controller", "class_find", "class_info", "class_relations", "class_edit",
                     "diagram_edit", "find_references", "rename_symbol", "workspace_symbols",
                     "search_files", "run_script", "script_status", "script_cancel", "new_file",
                     "add_target", "new_project", "project_templates", "terminal_run",
                     "terminal_output", "terminal_cancel", "git_status", "git_diff", "git_log", "git_blame", "git_commit",
                     "profile_list", "profile_report"})) {
        return {Rule::Allow, {}, {}};
    }
    if (among(tool, {"build_select", "build_configure", "build_run"})) {
        return {Rule::AskOnce, kBuildGroup, {}};
    }
    if (among(tool, {"debug_launch", "debug_stop", "debug_continue", "debug_step_over", "debug_step_into",
                     "debug_step_out", "debug_run_to", "debug_break", "debug_set_breakpoint",
                     "debug_set_data_breakpoint", "debug_remove_breakpoint", "debug_enable_breakpoint",
                     "profile_start", "profile_stop"})) {
        return {Rule::AskOnce, kDebugGroup, {}};
    }
    if (tool == "run_command" && request.commandSafe) {
        return {Rule::Allow, {}, {}};
    }
    return {Rule::AskEachTime, {}, {}};   // run_command, memory writes, and any tool this list does not know yet
}

Approvals::Action Approvals::onApprove(Request request, std::string& reason) {
    const Decision d = decide(request);
    request.rule = d.rule;
    request.group = d.group;
    reason.clear();
    switch (d.rule) {
    case Rule::Allow:
        return Action::Allow;
    case Rule::Deny:
        reason = d.reason;
        return Action::Deny;
    case Rule::AskOnce:
        if (always_.count(d.group) != 0) {
            reason = "always allowed (you)";
            return Action::Allow;
        }
        if (allowedForConversation(d.group)) {
            reason = "allowed for this conversation";
            return Action::Allow;
        }
        break;
    case Rule::AskEachTime:
        break;
    }
    queue_.push_back(std::move(request));
    return Action::Ask;
}

bool Approvals::offersConversation(const Request& request) {
    return request.rule == Rule::AskOnce || request.outsideFolder;   // outside: the sidecar keeps those exact paths
}

bool Approvals::answer(const std::string& id, Answer answer) {
    const auto it = std::find_if(queue_.begin(), queue_.end(), [&id](const Request& r) { return r.id == id; });
    if (it == queue_.end()) {
        return false;
    }
    if ((answer == Answer::AllowForConversation || answer == Answer::AllowAlways) && it->rule == Rule::AskOnce) {
        groups_.insert(it->group);
        if (answer == Answer::AllowAlways) {
            always_.insert(it->group);
        }
    }
    queue_.erase(it);
    return true;
}

bool Approvals::remove(const std::string& id) {
    const auto it = std::find_if(queue_.begin(), queue_.end(), [&id](const Request& r) { return r.id == id; });
    if (it == queue_.end()) {
        return false;
    }
    queue_.erase(it);
    return true;
}

void Approvals::setAlwaysAllowed(const std::string& text) {
    always_.clear();
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(',', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string name = text.substr(start, end - start);
        name.erase(0, name.find_first_not_of(" \t"));
        name.erase(name.find_last_not_of(" \t") + 1);
        if (name == kBuildGroup || name == kDebugGroup) {
            always_.insert(name);
        }
        start = end + 1;
    }
}

std::string Approvals::groupsText(const std::set<std::string>& groups) {
    std::string text;
    for (const std::string& g : groups) {
        text += (text.empty() ? "" : ", ") + g;
    }
    return text;
}

void Approvals::newConversation() {
    queue_.clear();
    groups_.clear();
}

std::string Approvals::action(const Request& request) {
    const std::string tool = ideTool(request.tool);
    if (request.outsideFolder) {
        return tool == "open_document" ? "open a file outside the open folder" : "read outside the open folder";
    }
    if (tool == "build_run") {
        return "build";
    }
    if (tool == "build_configure") {
        return "configure the build";
    }
    if (tool == "build_select") {
        return "choose the build preset";
    }
    if (tool == "debug_launch") {
        return "start debugging";
    }
    if (tool == "profile_start") {
        return "build a program and record its CPU use";
    }
    if (tool == "profile_stop") {
        return "end a recording";
    }
    if (request.group == kDebugGroup) {
        return "control the debugger (" + tool + ")";
    }
    if (tool == "run_command") {
        return "run an IDE command";
    }
    return "use " + tool;
}

std::string Approvals::detail(const Request& request) {
    const std::string tool = ideTool(request.tool);
    std::string text = tool.empty() || request.outsideFolder || request.inputJson.empty() ? request.summary : tool + " " + request.inputJson;
    if (text.size() > kMaxDetailChars) {
        text = text.substr(0, kMaxDetailChars) + "...";
    }
    return text;
}

std::string Approvals::scope(const Request& request) {
    if (request.rule == Rule::AskOnce) {
        return std::string("Covers ") + (request.group == kBuildGroup ? "configuring and building" : "running the debugger and recording profiles") +
               "; Always is for this folder, kept in your profile.";
    }
    if (request.outsideFolder) {
        return "Allow for this conversation covers these paths only.";
    }
    return "Asked every time.";
}

} // namespace claudepanel
