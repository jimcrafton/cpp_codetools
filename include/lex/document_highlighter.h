#pragma once

// Highlighting for a document of any size that is edited while it is looked at. Like SyntaxHighlighter it keeps the
// lexer's state at every line and lexes only what an edit changed, but it holds neither the text nor the spans: the
// text is read a few lines at a time from the caller's own storage, and each lexed line's spans go to the caller once.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "highlight.h"

namespace lex {

// A text by lines, each ending at "\n", "\r\n" or a lone '\r'; there is always at least one.
class LineSource {
public:
    virtual ~LineSource() = default;
    virtual std::size_t lineCount() const = 0;
    // Where a line starts; the text's length for the one past the last.
    virtual std::size_t lineStart(std::size_t line) const = 0;
    // The line an offset is on; between a '\r' and its '\n', the one they end.
    virtual std::size_t lineOf(std::size_t offset) const = 0;
    // L'\0' past the end.
    virtual wchar_t at(std::size_t offset) const = 0;
    // Replaces out with [start, end) of the text.
    virtual void read(std::size_t start, std::size_t end, std::wstring& out) const = 0;
};

class DocumentHighlighter {
public:
    struct LexedLine {
        std::size_t line = 0;
        std::size_t start = 0;                 // offset in the text
        std::size_t next = 0;                  // where the next line starts (the text's length for the last)
        std::wstring_view text;                // without its line break; gone after the call
        const std::vector<HighlightSpan>& spans;
    };
    using Sink = std::function<void(const LexedLine&)>;

    explicit DocumentHighlighter(const Language& language) : language_(language) { reset(1); }

    // Another text: nothing is lexed yet.
    void reset(std::size_t lineCount);
    // The text before became after: `removed` characters at `offset` gave way to others.
    void edited(const LineSource& before, std::size_t offset, std::size_t removed, const LineSource& after);

    std::size_t lineCount() const noexcept { return lines_.size(); }
    // The lines before this one are lexed for good; later ones may be too.
    std::size_t finalLines() const noexcept { return cursor_; }
    bool done() const noexcept { return cursor_ == lines_.size(); }

    // Goes on from finalLines(): lexes up to maxLines lines whose text or state at the start changed, skipping those that
    // stand. Returns how many it lexed. The source must hold the text as of the last reset() / edited().
    std::size_t advance(const LineSource& source, std::size_t maxLines, const Sink& sink);
    // Lexes what is not up to date in [first, last] before its turn, assuming the lines above it are as they were (or, never
    // lexed, that they leave nothing open). Where that was wrong advance() lexes the line again.
    std::size_t lexAhead(const LineSource& source, std::size_t first, std::size_t last, const Sink& sink);

private:
    // States by number, in states_: most lines share a few.
    using StateId = std::uint32_t;
    static constexpr StateId kNotLexed = 0;
    static constexpr StateId kStart = 1;   // LexState{}
    static constexpr std::size_t kFirstRead = 8;     // lines read at once, doubled as long as every line needs lexing
    static constexpr std::size_t kLongestRead = 512;

    struct LineState {
        StateId entry = kNotLexed;
        StateId exit = kNotLexed;
    };

    void replaceLines(std::size_t first, std::size_t removed, std::size_t inserted);
    StateId idOf(const LexState& state);
    void lexLine(const LineSource& source, std::size_t line, StateId entry, const Sink& sink);
    void readFrom(const LineSource& source, std::size_t line);
    LexState lexText(std::size_t start, std::size_t end, LexState state);
    void addSpans(std::size_t lineStart);

    const Language& language_;
    std::vector<LineState> lines_;
    std::size_t cursor_ = 0;
    std::vector<LexState> states_{ LexState{}, LexState{} };
    std::unordered_map<std::uint64_t, StateId> idOf_;   // of all but kStart

    // The lines read last.
    std::wstring text_;
    std::size_t textStart_ = 0;             // text_'s offset in the document
    std::size_t firstRead_ = 0;             // its first line
    std::vector<std::size_t> starts_;       // its lines' starts in text_, and its end
    std::size_t readLines_ = kFirstRead;
    std::unique_ptr<LexerBase> lexer_;      // over text_

    std::vector<Token> tokens_;
    std::vector<StyleId> styles_;
    std::vector<HighlightSpan> spans_;
};

}  // namespace lex
