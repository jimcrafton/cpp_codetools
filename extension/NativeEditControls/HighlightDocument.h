#pragma once

#include <newui/editedruns.h>
#include <newui/piecetree.h>
#include <newui/textfolding.h>
#include <newui/textstyle.h>
#include <newui/tokenruns.h>

#include <lex/document_highlighter.h>

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // How a language's text is colored line by line, as it is edited.
    struct HighlightLexer
    {
        const lex::Language* language = nullptr;
        // Its folds: C++'s follow from the lexed lines. Others give a function of the whole text (nullptr: no folds), which
        // runs once typing pauses, on a worker thread.
        bool cppFolds = false;
        std::function<std::vector<newui::text::TextFold>(const std::wstring& text)> folds;
    };

    // The lexer's side of a highlighted text: lexes what the edits changed and says what the colors there are now. Plain,
    // no UI; HighlightController and its worker share one, and only one thread uses it at a time.
    class HighlightDocument
    {
    public:
        // The colors of a stretch of whole lines; a token's kind is its lex::StyleId.
        struct Colors
        {
            std::size_t from = 0;
            std::size_t to = 0;
            newui::text::TokenRuns tokens;

            // The same place after an edit.
            void edit(const newui::text::TextEdit& edit);
            // Gives what is before `end` away.
            Colors takeUntil(std::size_t end);
            // A copy of what is in [start, end), as far as it is this one's.
            Colors within(std::size_t start, std::size_t end) const;
            // Takes over what newer has for a part of this.
            void renew(const Colors& newer);

        private:
            static newui::text::TokenRuns part(const newui::text::TokenRuns& tokens, std::size_t from, std::size_t to);
        };

        HighlightDocument(HighlightLexer lexer, const newui::text::PieceTree& text);

        // The text is `after` now. Edits come one by one, in order.
        void edit(const newui::text::TextEdit& edit, const newui::text::PieceTree& after);

        // Lexes on for up to maxLines lines. The stretches lexed, in order.
        std::vector<Colors> advance(std::size_t maxLines);
        // The lines that hold [from, to) before their turn: what is on screen.
        std::vector<Colors> lexAhead(std::size_t from, std::size_t to);
        bool done() const { return highlighter_.done(); }
        const HighlightLexer& lexer() const { return lexer_; }

        // Once done(): the squiggles for malformed and unterminated tokens, and the folds (sorted, none collapsed).
        std::vector<newui::text::TextStyleRange> problems() const;
        std::vector<newui::text::TextFold> folds() const;

    private:
        // What folds: marks on single characters, several of these when they share one.
        enum Mark : std::uint16_t
        {
            BraceOpens = 1,
            BraceCloses = 2,      // both only where the other is on another line
            CommentOpens = 4,     // on its '/'
            CommentCloses = 8,    // on its last '/'
            GroupOpens = 16,      // #if, #else: on the last character of the line
            GroupCloses = 32      // #else, #endif: on the '#'
        };
        struct Lexed;

        lex::DocumentHighlighter::Sink into(std::vector<Lexed>& stretches) const;
        std::vector<Colors> take(std::vector<Lexed> stretches);
        static void markFolds(const lex::DocumentHighlighter::LexedLine& line, newui::text::TokenRuns& marks);
        std::vector<newui::text::TextFold> cppFolds() const;

        HighlightLexer lexer_;
        lex::DocumentHighlighter highlighter_;
        newui::text::PieceTree text_;
        // Of the lines lexed, moved along with the edits.
        newui::text::TokenRuns marks_;
        newui::text::TokenRuns problems_;
    };
}
