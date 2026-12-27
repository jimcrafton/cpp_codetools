#include <lex/document_highlighter.h>

#include <stdexcept>

namespace lex {

void DocumentHighlighter::reset(std::size_t lineCount) {
    lines_.assign(lineCount, LineState{});
    cursor_ = 0;
}

void DocumentHighlighter::edited(const LineSource& before, std::size_t offset, std::size_t removed, const LineSource& after) {
    std::size_t first = before.lineOf(offset);
    std::size_t last = before.lineOf(offset + removed);
    // "\r\n" is one break: an edit between the two, or one that makes or breaks such a pair, changes the line beside it too.
    if (first > 0 && offset > 0 && before.at(offset - 1) == L'\r') {
        --first;
    }
    if (last + 1 < lines_.size() && before.at(offset + removed) == L'\n') {
        ++last;
    }
    const std::size_t kept = lines_.size() - (last + 1 - first);
    if (after.lineCount() <= kept) {
        reset(after.lineCount());   // not what the edit should have left: start over
        return;
    }
    replaceLines(first, last + 1 - first, after.lineCount() - kept);
}

void DocumentHighlighter::replaceLines(std::size_t first, std::size_t removed, std::size_t inserted) {
    if (first + removed > lines_.size() || lines_.size() - removed + inserted == 0) {
        throw std::runtime_error("DocumentHighlighter::replaceLines: lines the text does not have");
    }
    const auto at = lines_.begin() + static_cast<std::ptrdiff_t>(first);
    if (inserted > removed) {
        lines_.insert(at, inserted - removed, LineState{});
    } else {
        lines_.erase(at, at + static_cast<std::ptrdiff_t>(removed - inserted));
    }
    for (std::size_t i = first; i < first + inserted; ++i) {
        lines_[i] = LineState{};
    }
    cursor_ = first < cursor_ ? first : cursor_;
}

std::size_t DocumentHighlighter::advance(const LineSource& source, std::size_t maxLines, const Sink& sink) {
    if (source.lineCount() != lines_.size()) {
        throw std::runtime_error("DocumentHighlighter::advance: the text has other lines");
    }
    starts_.clear();
    std::size_t lexed = 0;
    for (; cursor_ < lines_.size(); ++cursor_) {
        const StateId entry = cursor_ == 0 ? kStart : lines_[cursor_ - 1].exit;
        if (lines_[cursor_].entry == entry) {
            continue;
        }
        if (lexed == maxLines) {
            break;
        }
        lexLine(source, cursor_, entry, sink);
        ++lexed;
    }
    return lexed;
}

std::size_t DocumentHighlighter::lexAhead(const LineSource& source, std::size_t first, std::size_t last, const Sink& sink) {
    if (source.lineCount() != lines_.size()) {
        throw std::runtime_error("DocumentHighlighter::lexAhead: the text has other lines");
    }
    starts_.clear();
    std::size_t lexed = 0;
    for (std::size_t line = first > cursor_ ? first : cursor_; line <= last && line < lines_.size(); ++line) {
        StateId entry = line == 0 ? kStart : lines_[line - 1].exit;
        if (entry == kNotLexed) {
            entry = lines_[line].entry != kNotLexed ? lines_[line].entry : kStart;
        }
        if (lines_[line].entry != entry) {
            lexLine(source, line, entry, sink);
            ++lexed;
        }
    }
    return lexed;
}

DocumentHighlighter::StateId DocumentHighlighter::idOf(const LexState& state) {
    if (state == LexState{}) {
        return kStart;
    }
    const std::uint64_t key = (static_cast<std::uint64_t>(state.mode) << 32) | state.aux;
    const auto found = idOf_.emplace(key, static_cast<StateId>(states_.size()));
    if (found.second) {
        states_.push_back(state);
    }
    return found.first->second;
}

void DocumentHighlighter::readFrom(const LineSource& source, std::size_t line) {
    // Twice as much as last time when that was all wanted.
    const bool goesOn = !starts_.empty() && line == firstRead_ + starts_.size() - 1;
    readLines_ = !goesOn ? kFirstRead : readLines_ < kLongestRead ? readLines_ * 2 : readLines_;
    const std::size_t end = lines_.size() - line < readLines_ ? lines_.size() : line + readLines_;
    firstRead_ = line;
    textStart_ = source.lineStart(line);
    source.read(textStart_, source.lineStart(end), text_);
    starts_.assign(1, 0);
    for (std::size_t i = 0; i < text_.size() && starts_.size() < end - line; ++i) {
        if (text_[i] == L'\n' || (text_[i] == L'\r' && (i + 1 == text_.size() || text_[i + 1] != L'\n'))) {
            starts_.push_back(i + 1);
        }
    }
    starts_.push_back(text_.size());
    if (starts_.size() != end - line + 1) {
        throw std::runtime_error("DocumentHighlighter::readFrom: the text's lines are not where its source says");
    }
    LexerOptions options;
    options.splitAtNewlines = true;
    lexer_ = language_.createLexer(text_, options);
}

void DocumentHighlighter::lexLine(const LineSource& source, std::size_t line, StateId entry, const Sink& sink) {
    if (starts_.empty() || line < firstRead_ || line - firstRead_ + 1 >= starts_.size()) {
        readFrom(source, line);
    }
    const std::size_t start = starts_[line - firstRead_];
    const std::size_t end = starts_[line - firstRead_ + 1];
    spans_.clear();
    lines_[line].entry = entry;
    lines_[line].exit = idOf(lexText(start, end, states_[entry]));
    std::size_t content = end;
    if (content > start && text_[content - 1] == L'\n') {
        --content;
    }
    if (content > start && text_[content - 1] == L'\r') {
        --content;
    }
    sink(LexedLine{ line, textStart_ + start, textStart_ + end, std::wstring_view(text_).substr(start, content - start), spans_ });
}

// One line, or a few where the language ends lines at more than LineSource does (JSON5: U+2028).
LexState DocumentHighlighter::lexText(std::size_t start, std::size_t end, LexState state) {
    Checkpoint from;
    from.offset = from.lineStart = start;
    from.state = state;
    lexer_->restore(from);
    tokens_.clear();
    for (std::size_t at = start; at < end;) {
        const Token token = lexer_->next();
        if (token.isEof()) {
            break;
        }
        at = token.end();
        tokens_.push_back(token);
        if (token.cls == TokenClass::Newline) {
            addSpans(start);
        }
    }
    addSpans(start);
    return lexer_->state();
}

void DocumentHighlighter::addSpans(std::size_t lineStart) {
    styles_.assign(tokens_.size(), StyleId::Default);
    language_.styleLine(text_, tokens_.data(), tokens_.size(), styles_.data());
    for (std::size_t i = 0; i < tokens_.size(); ++i) {
        const Token& token = tokens_[i];
        if (isTrivia(token.cls)) {
            continue;
        }
        HighlightSpan span;
        span.column = static_cast<std::uint32_t>(token.offset - lineStart);
        span.length = static_cast<std::uint32_t>(token.length);
        span.kind = token.kind;
        span.style = styles_[i];
        span.flags = token.flags;
        spans_.push_back(span);
    }
    tokens_.clear();
}

}  // namespace lex
