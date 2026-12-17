#include <claudepanel/message_log.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <sstream>

namespace claudepanel {

namespace {

json5::writer_params compactParams() {
    json5::writer_params wp;
    wp.compact = true;
    wp.json_compatible = true;
    return wp;
}

json5::writer_params indentedParams() {
    json5::writer_params wp;
    wp.json_compatible = true;
    return wp;
}

std::string written(const json5::value& v, const json5::writer_params& wp) {
    std::ostringstream os;
    json5::to_stream(os, v, wp, 0);
    return os.str();
}

std::string str(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

// One line, at most MessageLog::kMaxSummaryChars.
std::string oneLine(std::string text) {
    for (char& c : text) {
        if (c == '\r' || c == '\n' || c == '\t') {
            c = ' ';
        }
    }
    if (text.size() > MessageLog::kMaxSummaryChars) {
        text.resize(MessageLog::kMaxSummaryChars);
        text += "...";
    }
    return text;
}

std::string capped(std::string text) {
    if (text.size() > MessageLog::kMaxDetailBytes) {
        const std::size_t cut = text.size() - MessageLog::kMaxDetailBytes;
        text.resize(MessageLog::kMaxDetailBytes);
        text += "\n... (" + std::to_string(cut) + " more bytes not kept)";
    }
    return text;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// What a message says in a line: the field that matters for the common kinds, else its compact JSON.
std::string summaryOf(const std::string& type, const json5::value& doc) {
    if (type == "prompt" || type == "delta" || type == "error" || type == "refused" || type == "pathDenied") {
        return str(doc, "text");
    }
    if (type == "tool" || type == "approve") {
        const std::string tool = str(doc, type == "tool" ? "name" : "tool");
        if (!tool.empty()) {
            return tool + " " + written(mcp::jget(doc, "input"), compactParams());
        }
    }
    if (type == "turnFinished") {
        return "stop reason: " + str(doc, "stopReason");
    }
    if (type == "log") {
        const json5::value data = mcp::jget(doc, "data");
        const std::string text = str(data, "text");
        return text.empty() ? written(data, compactParams()) : text;
    }
    return written(doc, compactParams());
}

} // namespace

bool MessageLog::Filter::matches(const Entry& entry) const {
    if (!shown[static_cast<std::size_t>(entry.source)]) {
        return false;
    }
    if (text.empty()) {
        return true;
    }
    const std::string needle = lower(text);
    return lower(entry.kind).find(needle) != std::string::npos ||
           lower(entry.summary).find(needle) != std::string::npos ||
           lower(entry.detail).find(needle) != std::string::npos;
}

void MessageLog::onEvent(const SidecarEvent& e, Clock::time_point now) {
    if (e.type == "host.stderr") {
        add(Source::Stderr, "stderr", oneLine(e.line), capped(e.line), now);
        return;
    }
    // host.sent carries the line only; every other event its parsed message.
    std::shared_ptr<const mcp::JsonReply> message = e.message;
    if (!message) {
        auto parsed = std::make_shared<mcp::JsonReply>();
        if (json5::from_string(e.line, parsed->doc())) {
            add(e.type == "host.sent" ? Source::ToSidecar : Source::Host, e.type, oneLine(e.line), capped(e.line), now);
            return;
        }
        message = parsed;
    }
    const json5::value& doc = message->doc();
    std::string type = str(doc, "type");
    if (type.empty()) {
        type = e.type;
    }
    Source source = Source::FromSidecar;
    std::string kind = type;
    if (e.type == "host.sent") {
        source = Source::ToSidecar;
    } else if (e.type.rfind("host.", 0) == 0) {
        source = Source::Host;
        kind = e.type;
    } else if (type == "delta") {
        source = Source::Stream;
    } else if (type == "log") {
        source = Source::Sdk;
        kind = str(doc, "kind");
        if (kind == "engineStderr") {
            source = Source::Stderr;
        }
        const std::string direction = str(doc, "direction");
        if (!direction.empty()) {
            kind = direction + " " + kind;
        }
    }
    add(source, kind, oneLine(summaryOf(type, doc)), capped(written(doc, indentedParams())), now);
}

void MessageLog::addMcpCall(const std::string& tool, const std::string& argsJson, const std::string& replyJson,
                            bool failed, Clock::time_point now) {
    std::string detail = "arguments:\n";
    mcp::JsonReply args;
    detail += json5::from_string(argsJson, args.doc()) ? argsJson : written(args.doc(), indentedParams());
    detail += "\n\nanswer:\n";
    mcp::JsonReply reply;
    detail += json5::from_string(replyJson, reply.doc()) ? replyJson : written(reply.doc(), indentedParams());
    add(Source::Mcp, tool + (failed ? " (failed)" : ""), oneLine(argsJson), capped(detail), now);
}

void MessageLog::add(Source source, std::string kind, std::string summary, std::string detail, Clock::time_point now) {
    Entry entry;
    entry.number = next_++;
    entry.time = now;
    entry.source = source;
    entry.kind = redacted(std::move(kind));
    entry.summary = redacted(std::move(summary));
    entry.detail = redacted(std::move(detail));
    entries_.push_back(std::move(entry));
    while (entries_.size() > kMaxEntries) {
        entries_.pop_front();
        ++dropped_;
    }
}

void MessageLog::clear() {
    entries_.clear();
    dropped_ = 0;
}

std::vector<const MessageLog::Entry*> MessageLog::filtered(const Filter& filter) const {
    std::vector<const Entry*> out;
    for (const Entry& entry : entries_) {
        if (filter.matches(entry)) {
            out.push_back(&entry);
        }
    }
    return out;
}

const MessageLog::Entry* MessageLog::find(std::uint64_t number) const {
    if (entries_.empty() || number < entries_.front().number || number > entries_.back().number) {
        return nullptr;
    }
    return &entries_[static_cast<std::size_t>(number - entries_.front().number)];
}

const char* MessageLog::sourceName(Source source) {
    switch (source) {
    case Source::ToSidecar: return "IDE -> sidecar";
    case Source::FromSidecar: return "sidecar -> IDE";
    case Source::Stream: return "streaming";
    case Source::Sdk: return "SDK";
    case Source::Stderr: return "stderr";
    case Source::Mcp: return "IDE tool";
    case Source::Host: return "IDE";
    }
    return "";
}

std::string MessageLog::timeText(Clock::time_point time) {
    const std::time_t seconds = Clock::to_time_t(time);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(time.time_since_epoch()).count() % 1000;
    std::tm local{};
    localtime_s(&local, &seconds);
    char buffer[32];
    std::strftime(buffer, sizeof(buffer), "%H:%M:%S", &local);
    char out[40];
    std::snprintf(out, sizeof(out), "%s.%03d", buffer, static_cast<int>(ms < 0 ? ms + 1000 : ms));
    return out;
}

std::string MessageLog::redacted(std::string text) {
    const std::string hidden = "[token hidden]";
    std::size_t at = 0;
    while ((at = text.find(kTokenMarker, at)) != std::string::npos) {
        std::size_t end = at + std::char_traits<char>::length(kTokenMarker);
        while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '-' || text[end] == '_')) {
            ++end;
        }
        text.replace(at, end - at, hidden);
        at += hidden.size();
    }
    return text;
}

} // namespace claudepanel
