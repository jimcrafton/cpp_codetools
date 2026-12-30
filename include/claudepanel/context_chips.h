// Context chips (docs/ide-claude-panel-plan.md §6): what the IDE attaches to a prompt, each shown above the input and
// removable. Plain data and text: ClaudeController gathers the facts, this builds the text and caps it. The chips go
// into the user message as one marked block, never into the system prompt.
#pragma once

#include <claudepanel/problem_prompt.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace claudepanel {

struct Chip {
    enum class Kind { Document, Problems, DebugStop, Selection, File, Symbol, Summary, DesignerSelection, StagedDiff, MergeConflict };
    Kind kind = Kind::Document;
    std::string label;   // shown on the chip: "main.cpp:12", "2 problems"
    std::string text;    // what is sent: a heading line, then the body
    bool cut = false;    // the text was over kMaxChipBytes and says so
};

class ContextChips {
public:
    static constexpr std::size_t kMaxChipBytes = 8 * 1024;
    static constexpr std::size_t kMaxTotalBytes = 32 * 1024;
    static constexpr std::size_t kMaxSelectionLines = 200;   // more: the line range only
    static constexpr std::size_t kMaxFileLines = 300;        // more: the path only
    static constexpr std::size_t kMaxProblems = 20;
    static constexpr std::size_t kMaxFrames = 10;
    static constexpr std::size_t kMaxLocals = 40;
    static constexpr std::size_t kMaxValueChars = 200;
    static constexpr const char* kBlockStart = "<ide-context>";
    static constexpr const char* kBlockEnd = "</ide-context>";

    // A selection in a document: its text, first and last line (1-based, inclusive).
    struct Selection {
        std::string text;
        std::size_t firstLine = 0;
        std::size_t lastLine = 0;
    };

    // The active document: path relative to the folder, caret line, and the selection if there is one.
    static Chip document(const std::string& path, std::size_t caretLine, const std::optional<Selection>& selection);
    // A selection the user chose (Ask Claude, Explain, Fix).
    static Chip selection(const std::string& path, const Selection& selection);
    // The Designer's selection (its Ask Claude): the selected controls' subtree as .newui JSON5, capped like the others.
    static Chip designerSelection(const std::string& path, const std::string& newuiText);
    // The document's problems, the first kMaxProblems, as ProblemPrompt writes them.
    static Chip problems(const std::string& path, const std::vector<ProblemPrompt::Item>& items, const ProblemPrompt::Source& source);

    struct Frame {
        std::string function;
        std::string file;   // relative to the folder when under it
        std::size_t line = 0;
    };
    struct Local {
        std::string name;
        std::string type;
        std::string value;
    };
    struct Stop {
        std::string reason;     // "breakpoint 2", "exception 0xC0000005 (first chance)"
        std::string location;   // "main.cpp:14"
        std::vector<Frame> frames;
        std::vector<Local> locals;   // the selected frame's; empty: left out
        std::size_t selectedFrame = 0;
        bool withLocals = false;
    };
    static Chip debugStop(const Stop& stop);

    // @file: the text when under kMaxFileLines lines (nullopt: not readable), else the path only.
    static Chip file(const std::string& path, const std::optional<std::string>& text);
    // @symbol: its declaration's text and where it is declared and defined ("a.h:12").
    static Chip symbol(const std::string& qualifiedName, const std::string& kind, const std::string& declarationText,
                       const std::string& declaredAt, const std::string& definedAt);
    // A past conversation, for "Continue in a new conversation".
    static Chip summary(const std::string& title, const std::string& text);
    // `git diff --cached`, for a commit message: up to kMaxDiffBytes of it (its file list comes first).
    static constexpr std::size_t kMaxDiffBytes = 24 * 1024;
    static Chip stagedDiff(const std::string& diff);
    // One conflict of a merge: both versions of its lines, what they were before, and what is around them in the result. Too long
    // to send whole: cut, and not to be sent.
    struct MergeSides {
        std::string before;
        std::string mine;
        std::string theirs;
        std::string above;
        std::string below;
    };
    static Chip mergeConflict(const std::string& path, const MergeSides& sides);
    // What the first code fence of an answer has in it, with "\n" at each line's end; nothing without a whole one.
    static std::optional<std::string> fencedAnswer(const std::string& answer);

    // The context block for these chips, at most kMaxTotalBytes; the chips that did not fit are named. Empty for none.
    static std::string block(const std::vector<Chip>& chips);
    // The user message: the prompt, then the block.
    static std::string message(const std::string& prompt, const std::vector<Chip>& chips);
    // "main.cpp:12, 2 problems": the Context row's summary.
    static std::string labels(const std::vector<Chip>& chips);

    // How many lines: a last line without its end counts, an empty text has none.
    static std::size_t lineCount(const std::string& text);
    // At most `max` bytes, not inside a UTF-8 character.
    static std::string cutUtf8(const std::string& text, std::size_t max);

private:
    static Chip make(Chip::Kind kind, std::string label, std::string text);
    static std::string fenced(const std::string& body);
};

} // namespace claudepanel
