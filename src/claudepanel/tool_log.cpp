#include <claudepanel/tool_log.h>

#include <claudepanel/message_log.h>
#include <mcp/json.h>

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace claudepanel {

namespace {

std::tm localDate(ToolLog::Clock::time_point time) {
    const std::time_t seconds = ToolLog::Clock::to_time_t(time);
    std::tm local{};
    localtime_s(&local, &seconds);
    return local;
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash = (hash ^ c) * 1099511628211ull;
    }
    return hash;
}

}  // namespace

std::string ToolLog::quoted(const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : mcp::sanitizeUtf8(text)) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
            out += escaped;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

std::string ToolLog::shortenedArgs(const std::string& argsJson) {
    json5::document doc;
    if (json5::from_string(argsJson, doc) || !doc.is_object()) {
        return argsJson.size() <= kMaxArgChars ? quoted(argsJson) : quoted("<" + std::to_string(argsJson.size()) + " chars>");
    }
    std::string out = "{";
    for (const auto [key, value] : json5::object_view(doc)) {
        out += (out.size() > 1 ? "," : "") + quoted(key) + ":";
        if (value.is_string()) {
            const std::string text = value.get_c_str();
            if (text.size() <= kMaxArgChars) {
                out += quoted(text);
            } else {
                char hash[24];
                std::snprintf(hash, sizeof(hash), "%016llx", static_cast<unsigned long long>(fnv1a(text)));
                out += quoted("<" + std::to_string(text.size()) + " chars, fnv1a " + hash + ">");
            }
        } else {
            const std::string text = mcp::valueText(value);
            out += text.size() <= kMaxArgChars ? text : quoted("<" + std::to_string(text.size()) + " chars>");
        }
    }
    return out + "}";
}

std::string ToolLog::line(const Record& record) {
    std::string out = "{\"time\":" + quoted(MessageLog::timeText(record.time));
    char date[16];
    const std::tm local = localDate(record.time);
    std::strftime(date, sizeof(date), "%Y-%m-%d", &local);
    out += ",\"date\":" + quoted(date);
    out += ",\"conversation\":" + quoted(record.conversation);
    out += ",\"tool\":" + quoted(record.tool);
    out += ",\"args\":" + shortenedArgs(record.argsJson);
    out += ",\"outcome\":" + quoted(record.outcome);
    if (record.seconds >= 0.0) {
        char seconds[32];
        std::snprintf(seconds, sizeof(seconds), "%.3f", record.seconds);
        out += std::string(",\"seconds\":") + seconds;
    }
    out += ",\"policy\":" + quoted(record.policy) + "}";
    return MessageLog::redacted(out);
}

std::filesystem::path ToolLog::fileFor(Clock::time_point time) const {
    char date[16];
    const std::tm local = localDate(time);
    std::strftime(date, sizeof(date), "%Y-%m-%d", &local);
    return folder_ / (std::string(kFilePrefix) + date + kFileSuffix);
}

bool ToolLog::append(const Record& record) const {
    if (folder_.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(folder_, ec);
    std::ofstream out(fileFor(record.time), std::ios::binary | std::ios::app);
    out << line(record) << "\n";
    return static_cast<bool>(out);
}

int ToolLog::prune(Clock::time_point now) const {
    // Names sort by date: everything before the cutoff day's name goes.
    const std::string cutoff = fileFor(now - std::chrono::hours(24 * kKeepDays)).filename().string();
    int removed = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        const std::string prefix = kFilePrefix;
        const std::string suffix = kFileSuffix;
        const bool ours = name.size() == cutoff.size() && name.compare(0, prefix.size(), prefix) == 0 &&
                          name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
        if (ours && name < cutoff) {
            std::error_code removeError;
            if (std::filesystem::remove(it->path(), removeError)) {
                ++removed;
            }
        }
    }
    return removed;
}

}  // namespace claudepanel
