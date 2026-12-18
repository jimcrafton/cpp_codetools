// The Claude panel's conversation as styled text (docs/ide-claude-panel-plan.md §3): prompts, replies rendered from
// markdown with code blocks highlighted by lex, notes, and tool rows that expand to their input and result. No views:
// ClaudePanel shows text() and ranges(); each change says where the text started to differ.
#pragma once

#include <claudepanel/text_diff.h>
#include <lex/highlight.h>
#include <newui/textstyle.h>

#include <cstddef>
#include <string>
#include <vector>

namespace claudepanel {

class Conversation {
public:
    static constexpr const char* kUserHeaderStyle = "cv-user";
    static constexpr const char* kClaudeHeaderStyle = "cv-claude";
    static constexpr const char* kNoteStyle = "cv-note";
    static constexpr const char* kToolStyle = "cv-tool";
    static constexpr const char* kToolFailedStyle = "cv-tool-failed";
    static constexpr const char* kToolDetailStyle = "cv-tool-detail";
    static constexpr const char* kFileLinkStyle = "cv-file";
    static constexpr const char* kDiffSameStyle = "cv-diff-same";
    static constexpr const char* kDiffAddedStyle = "cv-diff-added";
    static constexpr const char* kDiffRemovedStyle = "cv-diff-removed";
    static constexpr const char* kDiffGapStyle = "cv-diff-gap";
    static constexpr std::size_t kMaxDiffLines = 400;   // shown per file; the rest is counted

    static constexpr wchar_t kCollapsed = 0x25B8;   // small right-pointing triangle
    static constexpr wchar_t kExpanded = 0x25BE;    // small down-pointing triangle
    static constexpr wchar_t kRunning = 0x2026;     // ellipsis
    static constexpr wchar_t kDot = 0x00B7;         // middle dot, between a row's summary, outcome and time
    static constexpr std::size_t kMaxDetailChars = 4000;
    static constexpr std::size_t kMaxInputSummaryChars = 60;
    static constexpr const char* kIdeToolPrefix = "mcp__codetools__";

    // The TextStyleSheet name for a lex style in a code block, or null for the control's own look.
    using CodeStyleName = const char* (*)(lex::StyleId);

    explicit Conversation(CodeStyleName codeStyle = nullptr) : codeStyle_(codeStyle) {}

    // Each returns where text() starts to differ from before (text().size() when it did not change).
    std::size_t addUser(const std::string& text);
    std::size_t appendAssistant(const std::string& delta);   // streamed; starts a reply after anything else
    std::size_t endReply();
    std::size_t addNote(const std::string& line);
    std::size_t toolStarted(const std::string& id, const std::string& name, const std::string& inputJson);
    // seconds: how long it ran, or negative when not known.
    std::size_t toolFinished(const std::string& id, const std::string& result, bool failed, double seconds = -1.0);
    // The user or a rule refused the newest running call of `name`: its row says "denied", not "failed".
    std::size_t toolDenied(const std::string& name);
    // A file the turn changed: a row "Changed a.cpp  +3 -1" that expands to the diff; the name opens the file at the
    // first change. path: UTF-8.
    std::size_t addFileChange(const std::string& path, const std::wstring& before, const std::wstring& after);
    // What the IDE attached to the prompt: a row "Context: main.cpp:12, 2 problems" that expands to exactly what was
    // sent. text: UTF-8.
    std::size_t addContext(const std::string& summary, const std::string& text);
    // "0.4 s", "12 s", "2 min 5 s".
    static std::wstring durationText(double seconds);
    void clear();

    // The blocks as JSON (an array), to keep the conversation; fromJson() shows them again, every row collapsed. False
    // (and nothing changes) for text that is not such an array.
    std::string toJson() const;
    bool fromJson(const std::string& json);
    // The prompts and the replies' text only, for a summary of the conversation.
    std::string transcript(std::size_t maxBytes) const;

    struct Click {
        enum class Kind { None, Toggled, OpenFile, OpenUrl };
        Kind kind = Kind::None;
        std::string target;          // the file (UTF-8) or URL
        int line = 0;                // OpenFile: 1-based, 0 when not known
        std::size_t changedFrom = 0; // Toggled: as the add* calls
    };
    // A click at `offset` in text(): a file name or link opens; anywhere else on a tool row's first line expands or
    // collapses it.
    Click click(std::size_t offset);

    const std::wstring& text() const { return text_; }
    const std::vector<newui::text::TextStyleRange>& ranges() const { return ranges_; }
    std::size_t toolRowCount() const;

    // "Read Workspace.cpp" for a tool and its input (JSON text). `file`/`line` get what the row can open, if anything.
    static std::string toolSummary(const std::string& name, const std::string& inputJson, std::string& file, int& line);

private:
    enum class Kind { User, Assistant, Note, Tool, Change, Context };
    struct Target {
        std::size_t start = 0;   // in the block's own text
        std::size_t length = 0;
        bool file = false;
        std::string target;
        int line = 0;
    };
    struct Block {
        Kind kind = Kind::Note;
        std::wstring source;     // the prompt, the reply's markdown, the note
        // Tool rows
        std::string id;
        std::string name;
        std::string input;
        std::string result;
        bool finished = false;
        bool failed = false;
        bool denied = false;
        double seconds = -1.0;
        bool expanded = false;
        // Change rows (name: the path)
        std::vector<TextDiff::Line> diff;
        // Rendered
        std::wstring text;
        std::vector<newui::text::TextStyleRange> ranges;   // relative to the block
        std::vector<Target> targets;
        std::size_t headerLength = 0;   // tool rows: the first line, without its newline
    };

    // continued: a reply part after a tool row, in a turn whose reply already has its header.
    void render(Block& block, bool first, bool continued) const;
    bool continues(std::size_t index) const;
    void renderTool(Block& block) const;
    void renderChange(Block& block) const;
    void renderContext(Block& block) const;
    std::size_t changed(std::size_t index);   // re-renders blocks from `index`, returns where text_ changed
    std::size_t append(Block block);
    std::size_t blockAt(std::size_t offset) const;

    CodeStyleName codeStyle_ = nullptr;
    std::vector<Block> blocks_;
    std::vector<std::size_t> starts_;   // each block's offset in text_
    std::wstring text_;
    std::vector<newui::text::TextStyleRange> ranges_;
    bool replyOpen_ = false;
};

} // namespace claudepanel
