#include <claudepanel/context.h>
#include <claudepanel/usage.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace claudepanel {

namespace {

std::string str(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

bool hasNumber(const json5::value& object, const char* key) {
    return mcp::jget(object, key).is_number();
}

std::int64_t integer(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_number() ? static_cast<std::int64_t>(v.get<double>()) : 0;
}

std::string tokensText(std::int64_t tokens) {
    return groupDigits(tokens) + (tokens == 1 ? " token" : " tokens");
}

std::string clockTime(std::time_t t) {
    std::tm local{};
    localtime_s(&local, &t);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
    return buffer;
}

// One row of a list: what it is called, its tokens, and its state ("not loaded", "deferred", its source).
struct Row {
    std::string name;
    std::int64_t tokens = 0;
    std::string note;
};

Row row(const json5::value& entry) {
    Row r;
    for (const char* key : {"name", "path", "agentType", "type"}) {
        r.name = str(entry, key);
        if (!r.name.empty()) {
            break;
        }
    }
    const std::string server = str(entry, "serverName");
    if (!server.empty()) {
        r.name = server + " / " + r.name;
    }
    r.tokens = integer(entry, "tokens");
    std::vector<std::string> notes;
    const json5::value loaded = mcp::jget(entry, "isLoaded");
    if (loaded.is_boolean() && !loaded.get_bool()) {
        notes.push_back("not loaded");
    }
    const json5::value deferred = mcp::jget(entry, "isDeferred");
    if (deferred.is_boolean() && deferred.get_bool()) {
        notes.push_back("deferred");
    }
    for (const char* key : {"source", "type"}) {
        const std::string value = str(entry, key);
        if (!value.empty() && value != r.name) {
            notes.push_back(value);
        }
    }
    for (std::size_t i = 0; i < notes.size(); ++i) {
        r.note += (i == 0 ? " (" : ", ") + notes[i];
    }
    if (!r.note.empty()) {
        r.note += ")";
    }
    return r;
}

// "Title\n  name: 1,234 tokens (note)\n ..." for an array of objects, largest first; nothing for an empty one.
std::string list(const json5::value& array, const char* title, std::size_t maxListed) {
    if (!array.is_array()) {
        return "";
    }
    std::vector<Row> rows;
    for (const json5::value& entry : json5::array_view(array)) {
        if (entry.is_object()) {
            rows.push_back(row(entry));
        }
    }
    if (rows.empty()) {
        return "";
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.tokens > b.tokens; });
    std::int64_t total = 0;
    for (const Row& r : rows) {
        total += r.tokens;
    }
    std::string out = std::string("\n") + title + " (" + std::to_string(rows.size()) + ", " + tokensText(total) + ")\n";
    for (std::size_t i = 0; i < rows.size() && i < maxListed; ++i) {
        out += "  " + (rows[i].name.empty() ? std::string("(unnamed)") : rows[i].name) + ": " +
               tokensText(rows[i].tokens) + rows[i].note + "\n";
    }
    if (rows.size() > maxListed) {
        out += "  ... and " + std::to_string(rows.size() - maxListed) + " more\n";
    }
    return out;
}

// An object whose shape the SDK does not pin down: its numbers, one level deep, as reported.
std::string numbers(const json5::value& object, const char* title) {
    if (!object.is_object()) {
        return "";
    }
    std::string body;
    for (const auto& [key, value] : json5::object_view(object)) {
        if (value.is_number()) {
            body += std::string("  ") + key + ": " + groupDigits(static_cast<std::int64_t>(value.get<double>())) + "\n";
        } else if (value.is_array()) {
            std::size_t count = 0;
            for (const json5::value& entry : json5::array_view(value)) {
                (void)entry;
                ++count;
            }
            body += std::string("  ") + key + ": " + std::to_string(count) + (count == 1 ? " entry" : " entries") + "\n";
        } else if (value.is_object()) {
            for (const auto& [inner, number] : json5::object_view(value)) {
                if (number.is_number()) {
                    body += std::string("  ") + key + "." + inner + ": " +
                            groupDigits(static_cast<std::int64_t>(number.get<double>())) + "\n";
                }
            }
        }
    }
    return body.empty() ? "" : std::string("\n") + title + "\n" + body;
}

} // namespace

void ContextTracker::onEvent(const SidecarEvent& e, std::time_t now) {
    if (e.type == "started") {
        fromEarlierConversation_ = reply_ != nullptr;
        error_.clear();
        return;
    }
    if (e.type != "context" || !e.message) {
        return;
    }
    const json5::value& doc = e.message->doc();
    const std::string append = str(doc, "systemAppend");
    if (!append.empty()) {
        systemAppend_ = append;
    }
    if (mcp::jget(doc, "usage").is_object()) {
        reply_ = e.message;
        replyAt_ = now;
        fromEarlierConversation_ = false;
        error_.clear();
        return;
    }
    const std::string error = str(doc, "error");
    setError(error.empty() ? "The engine's reply had no breakdown." : error, now);
}

void ContextTracker::setError(const std::string& error, std::time_t now) {
    error_ = error;
    errorAt_ = now;
}

std::string ContextTracker::report() const {
    std::string out;
    if (!error_.empty()) {
        out += "Could not read the context (" + clockTime(errorAt_) + "): " + error_ + "\n";
        if (reply_) {
            out += "Showing the last breakdown read.\n";
        }
        out += "\n";
    }
    if (!reply_) {
        if (error_.empty()) {
            out += "No context reported yet. The engine reports it after each turn, or press Refresh while a "
                   "conversation is running.\n";
        }
    } else {
        const json5::value usage = mcp::jget(reply_->doc(), "usage");
        const std::int64_t total = integer(usage, "totalTokens");
        const std::int64_t max = integer(usage, "maxTokens");
        out += "Context window: " + groupDigits(total) + " of " + tokensText(max);
        if (hasNumber(usage, "percentage")) {
            char percent[32];
            std::snprintf(percent, sizeof(percent), " (%.1f%%)", mcp::jget(usage, "percentage").get<double>());
            out += percent;
        }
        out += "\n";
        const std::int64_t raw = integer(usage, "rawMaxTokens");
        if (raw > max && max > 0) {
            out += "The model's window is " + tokensText(raw) + "; " + groupDigits(raw - max) +
                   " are held back for auto-compact.\n";
        }
        const std::string model = str(usage, "model");
        if (!model.empty()) {
            out += "Model: " + model + "\n";
        }
        const json5::value compact = mcp::jget(usage, "isAutoCompactEnabled");
        if (compact.is_boolean()) {
            out += std::string("Auto-compact: ") + (compact.get_bool() ? "on" : "off");
            if (compact.get_bool() && hasNumber(usage, "autoCompactThreshold")) {
                out += ", at " + tokensText(integer(usage, "autoCompactThreshold"));
            }
            out += "\n";
        }
        out += "Read at " + clockTime(replyAt_) +
               (fromEarlierConversation_ ? " (the last conversation; a new one has started)" : "") + "\n";

        out += list(mcp::jget(usage, "categories"), "By category", kMaxListed);
        out += list(mcp::jget(usage, "systemPromptSections"), "System prompt sections", kMaxListed);
        out += list(mcp::jget(usage, "systemTools"), "Built-in tools", kMaxListed);
        out += list(mcp::jget(usage, "deferredBuiltinTools"), "Deferred built-in tools", kMaxListed);
        out += list(mcp::jget(usage, "mcpTools"), "MCP tools", kMaxListed);
        out += list(mcp::jget(usage, "memoryFiles"), "Memory files", kMaxListed);
        out += list(mcp::jget(usage, "agents"), "Agents", kMaxListed);
        out += numbers(mcp::jget(usage, "messageBreakdown"), "Messages");
        out += numbers(mcp::jget(usage, "skills"), "Skills");
        out += numbers(mcp::jget(usage, "slashCommands"), "Slash commands");
    }

    out += "\nAdded by the IDE to the system prompt:\n";
    out += systemAppend_.empty() ? std::string("  (not reported yet)\n") : "  " + systemAppend_ + "\n";
    out += "\nPrompt attachments: none (this build attaches nothing to prompts).\n";
    return out;
}

} // namespace claudepanel
