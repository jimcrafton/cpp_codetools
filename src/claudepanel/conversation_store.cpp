#include "claudepanel/conversation_store.h"

#include "claudepanel/sidecar_host.h"

#include <mcp/json.h>

#include <mcp/json.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace claudepanel {

namespace {

std::string thousands(std::int64_t n) {
    char buffer[32];
    if (n >= 1000000) {
        std::snprintf(buffer, sizeof(buffer), "%.1fM", static_cast<double>(n) / 1e6);
    } else if (n >= 1000) {
        std::snprintf(buffer, sizeof(buffer), "%.1fk", static_cast<double>(n) / 1e3);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(n));
    }
    return buffer;
}

std::string str(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

double num(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_number() ? v.get<double>() : 0.0;
}

std::string number(double value) {
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return buffer;
}

} // namespace

std::string ConversationUsage::text() const {
    if (turns == 0) {
        return {};
    }
    return std::to_string(turns) + (turns == 1 ? " turn, " : " turns, ") + thousands(input + cacheRead + cacheCreation) +
           " in, " + thousands(output) + " out";
}

ConversationStore::ConversationStore(std::filesystem::path dir, std::string folder)
    : dir_(std::move(dir)), folder_(std::move(folder)) {}

bool ConversationStore::validId(const std::string& id) {
    return !id.empty() && id.size() <= 64 &&
           std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string ConversationStore::title(const std::string& prompt) {
    std::string line = prompt.substr(0, prompt.find_first_of("\r\n"));
    const std::size_t first = line.find_first_not_of(" \t");
    line = first == std::string::npos ? std::string() : line.substr(first);
    std::size_t chars = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80) {
            if (chars == kTitleChars) {
                return line.substr(0, i);
            }
            ++chars;
        }
    }
    return line;
}

std::string ConversationStore::toJson(const StoredConversation& c) {
    std::string out = "{\n";
    out += "  \"version\": " + std::to_string(kVersion) + ",\n";
    out += "  \"id\": " + mcp::jsonQuote(c.id) + ",\n";
    out += "  \"title\": " + mcp::jsonQuote(c.title) + ",\n";
    out += "  \"folder\": " + mcp::jsonQuote(c.folder) + ",\n";
    out += "  \"created\": " + std::to_string(static_cast<long long>(c.created)) + ",\n";
    out += "  \"updated\": " + std::to_string(static_cast<long long>(c.updated)) + ",\n";
    out += "  \"updatedMs\": " + std::to_string(static_cast<long long>(c.updatedMs)) + ",\n";
    out += "  \"sessionId\": " + mcp::jsonQuote(c.sessionId) + ",\n";
    out += "  \"model\": " + mcp::jsonQuote(c.model) + ",\n";
    out += "  \"usage\": {\"turns\": " + std::to_string(c.usage.turns) + ", \"input\": " + std::to_string(c.usage.input) +
           ", \"output\": " + std::to_string(c.usage.output) + ", \"cacheRead\": " + std::to_string(c.usage.cacheRead) +
           ", \"cacheCreation\": " + std::to_string(c.usage.cacheCreation) + ", \"costUsd\": " + number(c.usage.costUsd) + "},\n";
    out += "  \"blocks\": " + (c.blocksJson.empty() ? std::string("[]") : c.blocksJson) + "\n";
    out += "}\n";
    return out;
}

std::optional<StoredConversation> ConversationStore::fromJson(const std::string& text, std::string& error) {
    mcp::JsonReply doc;
    if (json5::from_string(text, doc.doc()) || !doc.doc().is_object()) {
        error = "not JSON";
        return std::nullopt;
    }
    const json5::value root = doc.doc();
    const json5::value version = mcp::jget(root, "version");
    if (!version.is_number() || static_cast<int>(version.get<double>()) != kVersion) {
        error = "not a version " + std::to_string(kVersion) + " conversation";
        return std::nullopt;
    }
    StoredConversation c;
    c.id = str(root, "id");
    if (!validId(c.id)) {
        error = "no valid id";
        return std::nullopt;
    }
    c.title = str(root, "title");
    c.folder = str(root, "folder");
    c.created = static_cast<std::time_t>(num(root, "created"));
    c.updated = static_cast<std::time_t>(num(root, "updated"));
    c.updatedMs = static_cast<std::int64_t>(num(root, "updatedMs"));   // missing in older files: 0
    c.sessionId = str(root, "sessionId");
    c.model = str(root, "model");
    const json5::value usage = mcp::jget(root, "usage");
    if (usage.is_object()) {
        c.usage.turns = static_cast<int>(num(usage, "turns"));
        c.usage.input = static_cast<std::int64_t>(num(usage, "input"));
        c.usage.output = static_cast<std::int64_t>(num(usage, "output"));
        c.usage.cacheRead = static_cast<std::int64_t>(num(usage, "cacheRead"));
        c.usage.cacheCreation = static_cast<std::int64_t>(num(usage, "cacheCreation"));
        c.usage.costUsd = num(usage, "costUsd");
    }
    const json5::value blocks = mcp::jget(root, "blocks");
    if (!blocks.is_array()) {
        error = "no blocks";
        return std::nullopt;
    }
    c.blocksJson = mcp::valueText(blocks);
    return c;
}

std::optional<StoredConversation> ConversationStore::load(const std::string& id, std::string& error) const {
    if (!valid() || !validId(id)) {
        error = "no such conversation";
        return std::nullopt;
    }
    const std::filesystem::path file = fileOf(id);
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec) {
        error = "cannot be read";
        return std::nullopt;
    }
    if (size > kMaxFileBytes) {
        error = "too large";
        return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::optional<StoredConversation> c = fromJson(text, error);
    if (!c) {
        return std::nullopt;
    }
    if (c->id != id) {
        error = "its id is not its file's name";
        return std::nullopt;
    }
    if (c->folder != folder_) {
        error = "it belongs to another folder (" + c->folder + ")";
        return std::nullopt;
    }
    return c;
}

std::vector<StoredConversation> ConversationStore::list(std::vector<std::string>& notes) const {
    std::vector<StoredConversation> found;
    if (!valid()) {
        return found;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path path = it->path();
        if (path.extension() != ".json") {
            continue;
        }
        const std::string id = path.stem().u8string();
        std::string error;
        if (!validId(id)) {
            notes.push_back("skipped " + path.filename().u8string() + ": not a conversation's name");
            continue;
        }
        if (std::optional<StoredConversation> c = load(id, error)) {
            found.push_back(std::move(*c));
        } else {
            notes.push_back("skipped " + path.filename().u8string() + ": " + error);
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const StoredConversation& a, const StoredConversation& b) {
        const std::int64_t at = a.updatedMs != 0 ? a.updatedMs : static_cast<std::int64_t>(a.updated) * 1000;
        const std::int64_t bt = b.updatedMs != 0 ? b.updatedMs : static_cast<std::int64_t>(b.updated) * 1000;
        return at != bt ? at > bt : a.created > b.created;
    });
    return found;
}

bool ConversationStore::save(const StoredConversation& conversation, std::string& error) const {
    if (!valid() || !validId(conversation.id)) {
        error = "nowhere to keep it";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    const std::filesystem::path file = fileOf(conversation.id);
    const std::filesystem::path temp = dir_ / (conversation.id + ".json.tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        StoredConversation copy = conversation;
        copy.folder = folder_;
        out << toJson(copy);
        if (!out) {
            error = "cannot write " + temp.u8string();
            return false;
        }
    }
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        error = "cannot replace " + file.u8string() + ": " + ec.message();
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

bool ConversationStore::remove(const std::string& id) const {
    if (!valid() || !validId(id)) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::remove(fileOf(id), ec) && !ec;
}

} // namespace claudepanel
