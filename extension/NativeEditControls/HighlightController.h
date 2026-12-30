#pragma once

#include <newui/runloop.h>
#include <newui/textfolding.h>
#include <newui/textstyle.h>

#include "EditorAppearance.h"
#include "HighlightDocument.h"

#include <lex/highlight.h>

#include <any>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    // ---- the lex -> newui bridge, shared by every highlighted editor -------------------------------

    // lex's (and EditorAppearance's) colors are 0xAARRGGBB.
    newui::Color colorFromArgb(std::uint32_t argb);
    std::uint32_t argbFromColor(const newui::Color& color);

    // The TextStyleSheet style name for a lex style (nullptr: drawn in the control's own look).
    const char* highlightStyleName(lex::StyleId style);

    // The squiggle styles' names (see highlightStyleSheet()): red for a problem, green for a warning.
    constexpr const char* kProblemStyleName = "problem";
    constexpr const char* kLinkStyleName = "link";   // under the pointer with Ctrl held, when it goes somewhere
    constexpr const char* kWarningStyleName = "warning";
    // The same for a line still being typed: the squiggle only, no line tint and no message after the line.
    constexpr const char* kQuietProblemStyleName = "problemQuiet";
    constexpr const char* kQuietWarningStyleName = "warningQuiet";

    // Find's matches: every match ("match") and the one being stepped to ("matchCurrent"), as a
    // background tint that reads on the theme's background.
    constexpr const char* kMatchStyleName = "match";
    constexpr const char* kCurrentMatchStyleName = "matchCurrent";
    // The same while Replace previews: the old text struck through and faded (the new text is an inlay beside it).
    constexpr const char* kReplacedMatchStyleName = "matchReplaced";
    constexpr const char* kCurrentReplacedMatchStyleName = "matchCurrentReplaced";

    // Every other real reference to the symbol under the caret (semantic, via
    // cpptools::Session::findOccurrences - not a lookalike-named symbol), as a distinct tint from
    // Find's own matches so both can be shown at once.
    constexpr const char* kOccurrenceStyleName = "occurrence";

    // The lines a jump from the explorer landed on (a template's declaration): the theme's accent over the whole line.
    constexpr const char* kTargetStyleName = "target";

    // The exact text a jump landed on (a template's use): the same accent behind just those characters.
    constexpr const char* kTargetSpanStyleName = "target-span";

    // A line tint for code the preprocessor skipped: one neutral shade, whatever skipped it.
    constexpr const char* kInactiveStyleName = "inactive";

    // kInactiveStyleName with the text faded: the theme background over it at half strength (TextStyle::overlayColor).
    constexpr const char* kInactiveFadedStyleName = "inactiveFaded";

    // A merge conflict's lines: the one that names a side (its text faded, the note after it in the side's color), the side's
    // own, what differs in them, and the line between the sides.
    constexpr const char* kMineHeadStyleName = "mergeMineHead";
    constexpr const char* kMineStyleName = "mergeMine";
    constexpr const char* kMineWordStyleName = "mergeMineWord";
    constexpr const char* kTheirsHeadStyleName = "mergeTheirsHead";
    constexpr const char* kTheirsStyleName = "mergeTheirs";
    constexpr const char* kTheirsWordStyleName = "mergeTheirsWord";
    constexpr const char* kMergeSeparatorStyleName = "mergeSeparator";

    // Collapses each of `folds` that starts where a collapsed one of `current` does, and expands the rest: a fresh
    // analysis does not know what was collapsed.
    void keepCollapsed(std::vector<newui::text::TextFold>& folds, const std::vector<newui::text::TextFold>& current);

    // `ranges` with the skipped-code lines (kInactiveStyleName) switched to the faded look when `fade`.
    std::vector<newui::text::TextStyleRange> withInactiveLook(const std::vector<newui::text::TextStyleRange>& ranges, bool fade);

    // lex's theme as a sheet: one style per highlightStyleName(), plus "problem" and "warning"
    // (squiggles) and "match" / "matchCurrent" (Find).
    // `fadeStrength` (percent) is how far kInactiveFadedStyleName moves the text's colors toward the theme's background.
    constexpr int kDefaultFadeStrength = 70;
    std::unique_ptr<newui::TextStyleSheet> highlightStyleSheet(const lex::Theme& theme, int fadeStrength = kDefaultFadeStrength);
    // A code control's font, text color and parts (background, gutter, selection, current line) from `look`; what it doesn't
    // set goes back to the control's defaults. The token colors are the style sheet's (below).
    void applyEditorLook(newui::TextFoldingControl& control, const EditorAppearance::Resolved& look);
    // The same with the editor parts a user set (Options > Fonts and Colors).
    std::unique_ptr<newui::TextStyleSheet> highlightStyleSheet(const EditorAppearance::Resolved& look, int fadeStrength = kDefaultFadeStrength);

    // The background and text of code shown outside an editor (the Claude panel), always both: from Fonts and Colors where they
    // are set, else the theme's. A background set without a text gets the black or white that shows on it.
    struct CodeColors
    {
        newui::Color background;
        newui::Color text;
    };
    CodeColors codeColors(const EditorAppearance::Resolved& look);

    // A squiggle (kProblemStyleName, or kWarningStyleName) over [start, start + length) of a text
    // textSize long - at least one character, so a zero-length problem (say "unexpected end of
    // input") still shows, on the last character when it is at the very end. Nothing for an empty
    // text.
    void addProblemRange(std::vector<newui::text::TextStyleRange>& ranges, std::size_t textSize,
        std::size_t start, std::size_t length, const char* style = kProblemStyleName);

    // Appends the colored runs `language` finds in text, and a squiggle for each problem token
    // (an error, or a malformed / unterminated one). Whole-document; thread-safe.
    void appendStyleRanges(const lex::Language& language, const std::wstring& text,
        std::vector<newui::text::TextStyleRange>& ranges);

    // Ranges computed for oldText, moved to where they are in newText. The difference is taken as
    // one edit (the text between their shared start and shared end): ranges wholly before it stay,
    // ranges wholly after it move by the change in length, and ranges touching it are dropped.
    std::vector<newui::text::TextStyleRange> shiftRangesThroughEdit(
        const std::vector<newui::text::TextStyleRange>& ranges,
        const newui::text::PieceTree& oldText, const newui::text::PieceTree& newText);

    // ---- the background passes ---------------------------------------------------------------------

    // What one pass over a text snapshot produces - plain data, built on a worker thread.
    struct HighlightResult
    {
        std::vector<newui::text::TextStyleRange> ranges;
        std::vector<newui::text::TextFold> folds;   // none collapsed
        // False when the text couldn't be analyzed well enough to say (say, it doesn't parse):
        // the control then keeps the folds it has, which it moves along with each edit.
        bool foldsValid = true;
        // Whatever else the language's owner wants back on the UI thread (a parse tree, ...); see
        // HighlightController::setOnApplied().
        std::any extra;
    };

    // Turns a text into a result. Runs on a worker thread: no UI state, thread-safe.
    using HighlightAnalyzer = std::function<HighlightResult(const std::wstring& text)>;

    // What the slower second pass produces: styled ranges (squiggles from a real parse) that are
    // shown on top of the first pass's, and whatever else the owner wants.
    struct HighlightOverlay
    {
        std::vector<newui::text::TextStyleRange> ranges;
        std::any extra;
    };
    using OverlayAnalyzer = std::function<HighlightOverlay(const std::wstring& text)>;

    // What a second pass can give before it ends: the colors of what it knows of the names (EditorAppearance::semanticIndex()
    // as their kinds), a stretch at a time.
    struct OverlayAsk
    {
        // The lines on screen, UTF-16 offsets into the text; worth doing first. Empty: not known.
        std::size_t visibleFrom = 0;
        std::size_t visibleTo = 0;
        std::function<void(HighlightDocument::Colors colors)> give;
        std::function<bool()> stale;   // the text changed: what is given now is dropped
    };
    using StagedOverlayAnalyzer = std::function<HighlightOverlay(const std::wstring& text, const OverlayAsk& ask)>;

    // Keeps a TextFoldingControl highlighted: after each edit, once typing pauses, it hands an O(1)
    // snapshot of the text to a worker running the analyzer, and applies the result on the run loop
    // - the colors and squiggles, and the folds (keeping collapsed the ones still there). A result
    // for text that has since changed is dropped and one worker runs at a time. With no run loop
    // running (tests) it analyzes and applies right away instead.
    //
    // With a HighlightLexer instead of an analyzer nothing goes over the whole text at an edit: a HighlightDocument is
    // told of each, lexes the lines it changed (the ones on screen first) and the control gets those lines' colors, as its
    // tokens, at once. A file just opened, or a comment opened at its top, is colored in steps while typing goes on. The
    // squiggles, the folds and setOnApplied()'s handler wait for the pause.
    //
    // An optional second pass (setOverlayAnalyzer) does the same on its own, longer pause, for what
    // costs more than lexing. Each set of ranges is its own style layer of the control (kColorsLayer
    // ...), so neither pass overwrites the other, the control moves each along with edits, and a
    // small change (the occurrence highlight) doesn't re-expand the colors. The passes expand their
    // layers on the worker too.
    //
    // Watches control.model() as it is when this is constructed - install the model you want
    // (HistoryTextModel) first. UI thread only. Safe to destroy at any time: a worker still running
    // finds the controller gone and does nothing.
    class HighlightController
    {
    public:
        HighlightController(newui::TextFoldingControl& control, HighlightAnalyzer analyzer);
        HighlightController(newui::TextFoldingControl& control, HighlightLexer lexer);
        ~HighlightController();
        HighlightController(const HighlightController&) = delete;
        HighlightController& operator=(const HighlightController&) = delete;

        // Called on the UI thread after each result is applied; the handler may move the result's
        // extra out.
        void setOnApplied(std::function<void(HighlightResult&)> handler) { onApplied_ = std::move(handler); }

        // How long typing must pause before the first pass starts (default 50 ms).
        void setDelay(std::chrono::milliseconds delay) { delays_[0] = delay; }

        // Changes what the first pass computes (a file of another language was loaded); takes effect from the
        // next pass. The second pass is removed by clearOverlayAnalyzer(), which also drops its squiggles.
        void setAnalyzer(HighlightAnalyzer analyzer);
        // Colors line by line in place of the first pass's analyzer, starting now. Nothing happens if it is this language's
        // already.
        void setLexer(HighlightLexer lexer);
        void clearOverlayAnalyzer();
        // No first pass until the next setAnalyzer(): its colors, squiggles and folds go.
        void clearAnalyzer();
        // Runs the passes there are on the text as it is, after their usual pauses. What is running now is dropped.
        void rerun();
        // Runs the second pass again on the text as it is (a setting it reads changed), after its usual pause.
        void rerunOverlay();
        // The theme (dark/light) or the appearance settings changed: restyle with the matching sheet.
        void refreshTheme();
        // The EditorAppearance language whose colors the sheet uses (EditorAppearance::kAll by default).
        void setLanguage(const std::string& language);
        // Whether skipped code (the overlay's kInactiveStyleName lines) shows its colors faded; on by default.
        void setFadeInactive(bool fade);
        // How strong the fade is, 0 to 100 percent (clamped); restyles the control.
        void setFadeStrength(int percent);

        // The second pass, and how long typing must pause before it starts (default 600 ms).
        void setOverlayAnalyzer(OverlayAnalyzer analyzer, std::chrono::milliseconds delay = std::chrono::milliseconds(600));
        void setStagedOverlayAnalyzer(StagedOverlayAnalyzer analyzer, std::chrono::milliseconds delay = std::chrono::milliseconds(600));
        // The same colors from elsewhere (bob's front end) for the text as it is now, in place of all there are. UI thread.
        void setMeanings(std::vector<HighlightDocument::Colors> stretches);
        // Drops the colors the second pass gave, and what a running one still gives.
        void clearMeanings();
        // Changes the second pass's pause; takes effect from the next edit.
        void setOverlayDelay(std::chrono::milliseconds delay) { delays_[kOverlayPass] = delay; }
        // Called on the UI thread after each overlay is applied; the handler may move its extra out.
        void setOnOverlayApplied(std::function<void(HighlightOverlay&)> handler) { onOverlayApplied_ = std::move(handler); }

        // Asked on the UI thread before a layer of problems (kLexerLayer, kOverlayLayer) is set: may change the ranges, and
        // returns whether it did.
        using ProblemFilter = std::function<bool(std::size_t layer, std::vector<newui::text::TextStyleRange>& ranges)>;
        void setProblemFilter(ProblemFilter filter) { problemFilter_ = std::move(filter); }

        // Run every pass on the current text and apply the results now, on this thread.
        void refresh();

        // A third set of ranges, shown along with the two passes' and kept apart from them: Find's
        // matches. They are for the text as it is now - the caller supplies new ones when it
        // changes (an edit doesn't move them). UI thread.
        void setExtraRanges(std::vector<newui::text::TextStyleRange> ranges);

        // A fourth, independent set: the symbol-occurrence highlight (every other real reference to
        // whatever's under the caret). Kept apart from setExtraRanges() so Find's matches and this
        // can both be shown together - one doesn't overwrite the other. Drops any request below
        // still running. UI thread.
        void setOccurrenceRanges(std::vector<newui::text::TextStyleRange> ranges);

        // Computes occurrence ranges for a text; runs on a worker thread.
        using OccurrenceQuery = std::function<std::vector<newui::text::TextStyleRange>(const std::wstring& text)>;
        // Runs query on a worker and shows its ranges, unless the text changed or a newer request
        // came meanwhile. One worker at a time; requests made while it runs collapse into the
        // latest. With no run loop running (tests) it runs now. UI thread.
        void requestOccurrenceRanges(OccurrenceQuery query);

        // Runs `lookup` on a worker with the text as it is now; what it returns runs on the UI thread, unless the
        // text changed meanwhile or this is gone. Lookups don't wait for each other. With no run loop (tests) both
        // run now. UI thread. `evenIfChanged`: the answer runs after an edit too (completion, still wanted while the word
        // is typed on; the answer checks that itself).
        using Lookup = std::function<std::function<void()>(const std::wstring& text)>;
        void requestLookup(Lookup lookup, bool evenIfChanged = false);

        // The jump-target tint (kTargetStyleName). Kept until the text is next edited, or replaced by
        // the next call. UI thread.
        void setTargetRanges(std::vector<newui::text::TextStyleRange> ranges);

        // The control's style layers, drawn in this order.
        static constexpr std::size_t kColorsLayer = 0;   // empty with a HighlightLexer: its colors are the control's tokens
        static constexpr std::size_t kOverlayLayer = 1;
        static constexpr std::size_t kExtraLayer = 2;
        static constexpr std::size_t kOccurrenceLayer = 3;
        static constexpr std::size_t kTargetLayer = 4;
        static constexpr std::size_t kLinkLayer = 6;    // CppEditor's: the name a Ctrl+click would follow
        static constexpr std::size_t kLexerLayer = 5;   // the first pass's squiggles, apart from its colors
        static constexpr std::size_t kHostLayer = 7;    // CppEditor::setHostMarks()
        static constexpr std::size_t kBuildLayer = 8;   // and the ones after it: CppEditor's build problems, a layer per preset

    private:
        static constexpr int kColorPass = 0;
        static constexpr int kOverlayPass = 1;
        static constexpr int kPasses = 2;

        struct PassState
        {
            bool running = false;   // a worker is in flight
            bool dirty = false;     // the text changed again while it ran
        };
        // Shared with the workers' completion tasks, so they can tell the controller is gone.
        struct State
        {
            // Held while a worker posts its result and while the destructor clears `alive`, so a worker
            // never posts to a run loop whose controller (and so, in practice, loop) is already gone.
            std::mutex mutex;
            bool alive = true;
            std::atomic<std::size_t> generation{ 0 };   // bumped on every text change, on the UI thread
            PassState passes[kPasses];
            bool occurrenceRunning = false;
            std::size_t occurrenceRequest = 0;   // bumped on every occurrence request or set
        };

        // A HighlightDocument and what goes between this and the worker that uses it.
        struct LexWork;
        struct UnlexedEdit
        {
            newui::text::TextEdit edit;
            std::size_t serial = 0;
        };

        void connectModel();
        void handleTextChanged();
        void handleEdit(const newui::text::TextEdit& edit);
        void dropLexer();
        void startDocument(HighlightLexer lexer);
        void scheduleLexing(newui::RunLoop& loop);
        // `settle`: hand over the squiggles and folds too once all is lexed.
        void startLexing(newui::RunLoop& loop, bool settle);
        void refreshLexed();
        // Takes colors for the text as of edit `serial`; giving them to the control is applyWaiting()'s.
        void takeLexed(std::vector<HighlightDocument::Colors>& colors, std::size_t serial, bool onScreenFirst);
        // Some of them, for kApplyFor: colors that change fonts have their lines laid out again.
        void applyWaiting(newui::RunLoop* loop);
        void applyOnScreen();   // what waits for the lines on screen
        void applySettled();
        std::pair<std::size_t, std::size_t> onScreen() const;
        std::pair<std::size_t, std::size_t> linesOnScreen() const;   // whole ones; empty before the first layout
        // Some of the second pass's colors, for kApplyFor, the lines on screen first.
        void applyMeanings(newui::RunLoop* loop);
        void applyProblemsAndFolds(HighlightResult&& result, std::vector<newui::text::TextStyleRange>&& problems);
        bool hasPass(int pass) const;
        void startOccurrenceQuery(newui::RunLoop& loop);
        void schedule(int pass, newui::RunLoop& loop);
        void startPass(int pass, newui::RunLoop& loop);
        // `expanded` was built from the ranges with `expandedWith` (nullptr: not built).
        void applyColors(HighlightResult&& result, std::vector<newui::text::TextStyleRange>&& problems, newui::text::ExpandedStyleLayer&& expanded,
            const newui::TextStyleSheet* expandedWith);
        // The same for the overlay; `ranges` already have the inactive look `faded` asked for.
        void applyOverlay(HighlightOverlay&& overlay, std::vector<newui::text::TextStyleRange>&& ranges,
            newui::text::ExpandedStyleLayer&& expanded, const newui::TextStyleSheet* expandedWith, bool faded);

        newui::TextFoldingControl& control_;
        HighlightAnalyzer analyzer_;
        std::shared_ptr<LexWork> lexWork_;     // or this
        std::vector<UnlexedEdit> unlexed_;     // the edits its colors do not have yet
        std::deque<HighlightDocument::Colors> waiting_;   // lexed, not the control's yet
        struct Settled
        {
            HighlightResult result;
            std::vector<newui::text::TextStyleRange> problems;
            std::size_t serial = 0;
        };
        std::pair<std::size_t, std::size_t> screenDone_;   // on screen when they last got theirs
        std::optional<Settled> settled_;       // for after them
        newui::RunLoop::TimerHandle applyTimer_ = newui::RunLoop::kInvalidTimerHandle;
        static constexpr std::chrono::milliseconds kApplyFor{ 5 };
        static constexpr std::chrono::milliseconds kApplyEvery{ 4 };
        static constexpr std::size_t kLeastCharacters = 16 * 1024;
        static constexpr std::size_t kMostCharacters = 128 * 1024;
        std::size_t applyCharacters_ = kLeastCharacters;   // at a time: more while that is quick
        std::size_t editSerial_ = 0;
        newui::RunLoop::TimerHandle lexTimer_ = newui::RunLoop::kInvalidTimerHandle;
        static constexpr std::chrono::milliseconds kLexDelay{ 10 };       // after the first edit not lexed
        static constexpr std::chrono::milliseconds kHandoverEvery{ 100 };
        static constexpr std::size_t kLexLines = 2000;                    // between looks for new edits
        StagedOverlayAnalyzer overlayAnalyzer_;
        std::deque<HighlightDocument::Colors> meanings_;   // given by it, not the control's yet
        std::size_t meaningsTurn_ = 0;                     // bumped by clearMeanings()
        newui::RunLoop::TimerHandle meaningsTimer_ = newui::RunLoop::kInvalidTimerHandle;
        OccurrenceQuery pendingOccurrence_;   // the latest request not yet started
        std::function<void(HighlightResult&)> onApplied_;
        std::function<void(HighlightOverlay&)> onOverlayApplied_;
        ProblemFilter problemFilter_;
        std::chrono::milliseconds delays_[kPasses] = { std::chrono::milliseconds(50), std::chrono::milliseconds(600) };
        std::shared_ptr<State> state_;
        newui::RunLoop* loop_ = nullptr;
        newui::RunLoop::TimerHandle timers_[kPasses] = { newui::RunLoop::kInvalidTimerHandle, newui::RunLoop::kInvalidTimerHandle };

        bool fadeInactive_ = true;
        int fadeStrength_ = kDefaultFadeStrength;
        std::string language_ = EditorAppearance::kAll;
        struct Sheet
        {
            newui::TextStyleSheet* sheet = nullptr;
            std::vector<std::string> semanticStyles;   // EditorAppearance::semanticStyles()
        };
        const Sheet& currentLook() const;
        newui::TextStyleSheet* currentSheet() const { return currentLook().sheet; }
        void useSheet();   // the control draws with the current one
    };
}
