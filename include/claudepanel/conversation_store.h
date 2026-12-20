// The Claude panel's conversations for one folder (docs/ide-claude-panel-plan.md C-5): one JSON file each in the
// folder's private state (%LOCALAPPDATA%\codetools\workspaces\<key>\conversations\), never in .codetools\. A file holds
// the conversation's id, title, times, the engine's session id, the model, usage totals and the blocks as the panel
// renders them (claudepanel::Conversation's JSON).
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace claudepanel {

struct ConversationUsage {
    int turns = 0;
    std::int64_t input = 0;
    std::int64_t output = 0;
    std::int64_t cacheRead = 0;
    std::int64_t cacheCreation = 0;
    double costUsd = 0.0;   // the engine's estimate (what the same tokens would cost on the API)

    // "3 turns, 12.4k in, 2.1k out" (empty before the first turn).
    std::string text() const;
};

struct StoredConversation {
    std::string id;          // [0-9a-f]+, the file's name
    std::string title;
    std::string folder;      // Workspace::identity of its folder
    std::time_t created = 0;
    std::time_t updated = 0;
    std::int64_t updatedMs = 0;   // the same to the millisecond (orders saves within one second); 0: updated * 1000
    std::string sessionId;   // the engine's, from its last turn; empty: it never ran
    std::string model;       // empty: the engine's default
    ConversationUsage usage;
    std::string blocksJson = "[]";
};

class ConversationStore {
public:
    static constexpr std::size_t kTitleChars = 60;
    static constexpr int kVersion = 1;
    static constexpr std::uintmax_t kMaxFileBytes = 64u << 20;

    ConversationStore() = default;
    // dir: the conversations folder; folder: the identity its files must name.
    ConversationStore(std::filesystem::path dir, std::string folder);

    bool valid() const { return !dir_.empty(); }
    const std::filesystem::path& dir() const { return dir_; }

    // Newest (by updated) first. A file that cannot be read, or that names another folder, is skipped with a line in
    // `notes`.
    std::vector<StoredConversation> list(std::vector<std::string>& notes) const;
    std::optional<StoredConversation> load(const std::string& id, std::string& error) const;
    // Written whole to a temporary file, then moved over the old one.
    bool save(const StoredConversation& conversation, std::string& error) const;
    bool remove(const std::string& id) const;

    // The first prompt's first line, cut to kTitleChars characters (not bytes).
    static std::string title(const std::string& prompt);
    static bool validId(const std::string& id);
    static std::string toJson(const StoredConversation& conversation);
    static std::optional<StoredConversation> fromJson(const std::string& text, std::string& error);

private:
    std::filesystem::path fileOf(const std::string& id) const { return dir_ / (id + ".json"); }

    std::filesystem::path dir_;
    std::string folder_;
};

} // namespace claudepanel
