#pragma once
#include <Windows.h>
#include <chrono>
#include <cstddef>
#include <cstdint>

#include <newui/controls.h>
#include <newui/runloop.h>
#include <newui/textfolding.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <lex/bob_outline.h>
#include "CallSite.h"
#include "CompletionController.h"
#include "CompletionUnit.h"
#include "CodeFormat.h"
#include "CppDiagnostics.h"
#include "ProblemList.h"
#include "DocumentEditService.h"
#include "EditorTyping.h"
#include "EditorNotice.h"
#include "EditorStatusBar.h"
#include "FindReplaceController.h"
#include "HighlightController.h"
#include "HoverTooltip.h"
#include "MinimapStrip.h"
#include "NativeEditor.h"
#include "Settings.h"
#include "ThemeEvents.h"

namespace CodeToolsVsix
{
    // Hosts a real newui::RootView (standalone - no Application/Frame, see newui's HANDOFF.md
    // Part 91) with the scrolled, editable source (textControl_: syntax highlighted, foldable, with
    // undo) above a status row, as a child of hwndParent. The symbol outline lives in the Solution
    // Explorer's Symbols view, not here. Replaces StandInEditControl's hand-rolled Win32 window - see "win32 loop in
    // VSIX.docx" (D:\code\newui) for the hosting architecture this follows: this control's
    // RootView lives entirely on the edit thread (NativeEditManager's dedicated RunLoop thread), never on the
    // caller's (VS's UI) thread.
    //
    // The VS-communication contract itself (windowHandle()/isDirty()/RootView storage/teardown)
    // lives in EditorControlBase - shared with whatever a future visual designer editor type
    // ends up being; this class only adds the C++-source-specific content (the source TextControl)
    // and the load/save/execCommand behavior that goes with them.
    //
    // Every public method here (aside from the constructor, which is only ever called from
    // NativeEditManager::runOnEditThread() - see NativeEditor.h for where that
    // marshaling actually happens) touches RootView/TextControl state directly with no
    // thread-safety of its own - callers are responsible for only ever reaching this class from
    // the edit thread.
    class CppEditor : public NativeEditor, public IEditableDocument
    {
    public:
        // Constructs the RootView as a child of hwndParent filling (x, y, width, height). Must
        // be called on the edit thread. On success, windowHandle() returns the new
        // control's real HWND; on failure it stays null (check before use - the constructor
        // itself can't fail loudly, matching this DLL's existing "return null/false, don't
        // throw across the P/Invoke boundary" convention).
        CppEditor(HWND hwndParent, int x, int y, int width, int height);

        // contentHost: see NativeEditManager::createEditor()'s own comment - nullptr (default)
        // means the editor's views are added directly to rootView, matching every
        // pre-existing caller.
        CppEditor(newui::RootView* rootView, newui::SubView* contentHost = nullptr);
        ~CppEditor() override;

        // What a file is, which decides how its text is analyzed: C++ is colored, folded and parsed by libclang
        // for problems; CMake and bob (.bob, .bobi) are colored and folded; Python (.py, .pyw) is colored; anything else is
        // plain text.
        enum class FileKind { Cpp, CMake, Bob, Python, Plain };
        static FileKind fileKindFor(const std::wstring& path);
        // Whose colors and font it takes (EditorAppearance::languages()).
        static const char* appearanceLanguage(FileKind kind);
        FileKind fileKind() const { return fileKind_; }
        // How much is worked out for the text: less for a large file (Settings::kLargeFileAnalysisMb, kLargeFileColorsMb;
        // docs/large-files.md), decided when it is loaded and when it grows past a limit. A notice above the text says what is off.
        enum class Analysis { Full, ColorsOnly, None };
        Analysis analysis() const { return analysis_; }
        // Whether libclang or bob may look at the text: errors, completion, Go to Definition, unsaved text for the index.
        bool analyzes() const { return analysis_ == Analysis::Full; }
        // The user wants all of it for this file whatever its size, until another is loaded or it is closed.
        void analyzeAnyway();
        // Runs the pass that parses the text again, though it hasn't changed.
        void analyzeAgain();
        // The line comment Ctrl+/ toggles: "//" for C++, "#" for CMake, bob and Python, none (no toggle) for plain text.
        static std::wstring lineCommentFor(FileKind kind);

        // Reads filePath (UTF-8) into the source TextControl; the parse for problems follows in the
        // background. Returns false only on I/O failure.
        bool load(const wchar_t* filePath, std::size_t filePathLength) override;
        bool loadNew(const std::wstring& path, const std::wstring& text) override;
        bool isNewDocument() const override { return newDocument_; }

        // Writes the source TextControl's current text to filePath (UTF-8). Returns false on I/O failure.
        bool save(const wchar_t* filePath, std::size_t filePathLength) override;
        bool documentText(std::wstring& out) const override;
        bool replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text) override;
        bool replaceDocumentEdits(const std::vector<TextEdit>& edits) override;
        bool viewPosition(ViewPosition& out) const override;
        // Changes with every change to the text (what snapshot() reports, without copying the text).
        std::uint64_t editVersion() const { return editVersion_; }
        bool restoreViewPosition(const ViewPosition& position) override;

        // Editing commands act on the source pane (false when there is nothing to undo / redo / copy /
        // paste). Find / Replace / GotoLine open the Find and Go to line overlays (a GotoLine that names a
        // line goes straight there; text the command carries seeds the search). Anything else is logged.
        bool execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args) override;
        bool canUndo() const override;
        bool canRedo() const override;

		// contentHost: see the constructor's own comment above.
		bool setupUI(newui::RootView* root, newui::SubView* contentHost = nullptr);

        // Scrolls to a 1-based line, a third down the view; the caret and the focus stay. scrollTop() and back: a preview's
        // way out.
        void previewLine(std::size_t line);
        float scrollTop() const;
        void setScrollTop(float top);

        // IEditableDocument, so other editors (the Designer) can edit this file's live text through
        // documentEditService() - registered under the path of the last load()/save(). Text and edit
        // offsets are UTF-16, the model's own. All edits of one call are a single undo step; the
        // snapshot's version changes on every change to the text.
        DocumentSnapshot snapshot() const override;
        EditStatus applyEdits(std::uint64_t expectedVersion, const std::vector<TextEdit>& edits) override;

        // The editable source's control (a TextFoldingControl: line numbers, folding, colors) and the
        // ScrollView that scrolls it - for tests.
        newui::TextFoldingControl* textControl() const { return textControl_; }
        newui::ScrollView* scrollView() const { return scrollView_; }
        // Find / Replace / Go to line (null if construction failed) - for tests.
        FindReplaceController* findReplace() const { return find_.get(); }
        EditorStatusBar* statusBar() const { return status_.get(); }
        // The bar above a bob file's text with the path to the caret ("shapes > Rectangle > public > width"); hidden
        // for other files. Clicking it lists the whole outline; picking an entry goes to its line.
        newui::Label* breadcrumb() const { return breadcrumb_; }
        // The line above the text about the whole file. A language's own (setNotice(), empty: none) goes before the one about
        // a large file; onNoticeAction is the button of the language's.
        EditorNotice* notice() const { return notice_; }
        void setNotice(const std::string& message, const std::string& action);
        newui::Delegate<CppEditor> onNoticeAction;
        // A bar of the host's right above the text; the editor's view tree owns it from here on.
        void addBar(newui::SubView* bar);
        // The host's own marks: ranges in highlightStyleSheet()'s styles (they move with edits), and ticks in the overview strip
        // (which don't).
        void setHostMarks(std::vector<newui::text::TextStyleRange> ranges, std::vector<MinimapStrip::Mark> ticks);
        // More ticks there, behind all others: a profile's heat, whose marks in the margin are foldingController()->setHeatMarks().
        void setHeatTicks(std::vector<MinimapStrip::Mark> ticks);
        // No problems found in the text as it is typed, in the editor or for the lists, while they would only be about something
        // else (conflict markers). Turned off again, they are looked for anew.
        void setProblemsHidden(bool hidden);
        bool problemsHidden() const { return problemsHidden_; }
        const std::vector<lex::bob::OutlineItem>& outline() const { return outline_; }
        // bobc's outline (bobc --serve) for the text at `version` (editVersion()). The breadcrumb and outline menu use
        // it while the text is that version, and the lexer's outline otherwise.
        void setServerOutline(std::uint64_t version, std::vector<lex::bob::OutlineItem> items);
        // What the names are, from bob, for the text of edit `version` (bytes into it as UTF-8, in order).
        void setServerMeanings(std::uint64_t version, const std::vector<cpptools::SemanticToken>& tokens);
        void clearServerMeanings();
        bool outlineFromServer() const { return outlineFromServer_; }
    private:
        static constexpr float kFirstLineSlack = 1.0f;   // a first line cut by less than this still counts as the first
        std::uint64_t editVersion_ = 1;
        std::filesystem::path registeredPath_;
        bool newDocument_ = false;   // loadNew(): not on disk until saved
        bool loadContent(const std::wstring& path, const std::string& contentUtf8);
        void registerForEdits(const std::wstring& path);
        // Gives the explorer's analyses this editor's text while it differs from the file on disk (WorkspaceInfo), and
        // takes it back once it is saved, reloaded or closed.
        void publishUnsavedText();

        // The source and the ScrollView that scrolls it, owned by the base's RootView child tree.
        newui::ScrollView* scrollView_ = nullptr;
        // Tells the tabs when canUndo() or canRedo() turned.
        void historyChanged();
        bool couldUndo_ = false;
        bool couldRedo_ = false;
        bool settingText_ = false;   // load() is replacing the text

        newui::TextFoldingControl* textControl_ = nullptr;   // editable source; keeps its edits for undo
        CompletionController* completion_ = nullptr;         // owned by textControl_
        // Colors, folds and syntax-error squiggles for textControl_, computed off the UI thread.
        std::unique_ptr<HighlightController> highlight_;
        // EditorCommand::HighlightLines: args->text1 "first:last", 1-based and inclusive.
        bool highlightLines(const EditorCommandArgs* args);
        // EditorCommand::HighlightSpan: args->text1 "line:column:endLine:endColumn", 1-based.
        bool highlightSpan(const EditorCommandArgs* args);
        // EditorCommand::SetGutterMarks: args->text1 "b:12,20;d:5;c:30", 1-based lines.
        bool setGutterMarks(const EditorCommandArgs* args);
        std::function<void(std::size_t)> marginClicked_;
        void showGutterMarks();
        bool fixMarkShown(std::size_t line) const;
        std::vector<newui::GutterMark> hostMarks_;   // setGutterMarks()'
        std::vector<std::size_t> fixLines_;
        std::vector<CppProblem> cppProblems_;
        bool problemsHidden_ = false;
        std::vector<MinimapStrip::Mark> hostTicks_;
        std::vector<MinimapStrip::Mark> heatTicks_;
        std::vector<MinimapStrip::Mark> problemTicks_;
        void showTicks();
        static constexpr std::size_t kFormatEdits = 400;   // more are joined: each one moves folds, colors and layout along
    public:
        void setMarginClickedHandler(std::function<void(std::size_t)> handler) override { marginClicked_ = std::move(handler); }
        void showBuildProblems(const std::string& source, std::uint64_t run, const std::vector<BuildProblem>& problems) override;
        // The same for problems found in the text as it is typed: they replace the source's last ones, and new ones wait while
        // the user is still typing (problemsWhileTyping()).
        void showLiveProblems(const std::string& source, const std::vector<BuildProblem>& problems);
        // How long the caret's line may stay unfinished before its new problems show.
        static constexpr std::chrono::milliseconds kTypingPause{ 2000 };
        // The messages of the problems at an offset, as the tooltip shows them.
        std::string problemsAt(std::size_t offset) const;

        // The pointer has rested kHoverDelay on the character at this UTF-16 offset, with no problem to show there. A
        // listener that knows what the name there is answers with showHover().
        newui::Delegate<CppEditor, std::size_t> onPointerRest;
        // Shows `text` (UTF-8) under the pointer, if it is still on `offset` and the text hasn't changed since
        // `version` (editVersion()). Dropped otherwise.
        void showHover(std::size_t offset, std::uint64_t version, const std::string& text);
        static constexpr std::chrono::milliseconds kHoverDelay{ 500 };

        // Formatting (CodeFormat.h), as one undo step: the caret and selections stay on their code, and the caret's line (else the
        // first one shown) where it is on the screen.
        struct FormatReport
        {
            bool ok = false;           // false: not formatted, `message` says why
            bool noStyle = false;      // because there is no .clang-format
            std::size_t changes = 0;
            std::string message;
        };
        FormatReport formatNow(const FormatAsk& ask);
        // For a large text: worked out on a worker, then made unless the text changed meanwhile, then onFormatted.
        void formatLater(const FormatAsk& ask);
        newui::Delegate<CppEditor, const FormatReport&> onFormatted;
        FormatReport applyFormat(const std::wstring& text, const FormatPlan& plan);   // `text`: what the plan was made for
        static constexpr std::size_t kFormatInline = 200 * 1024;   // characters (about 0.15 s); more are for formatLater()
        // The lines (0-based, first and last) the selections touch: the carets' lines when nothing is selected.
        std::vector<std::pair<std::size_t, std::size_t>> selectedLines() const;

        // What the last libclang parse found, with fixes; none for other kinds of file.
        const std::vector<CppProblem>& cppProblems() const { return cppProblems_; }
        newui::Delegate<CppEditor> onCppProblems;

        // Light bulbs in the margin on the 0-based lines that have a quick fix, but where a line has another mark there.
        void setFixLines(std::vector<std::size_t> lines);
        const std::vector<std::size_t>& fixLines() const { return fixLines_; }
        newui::Delegate<CppEditor, std::size_t> onFixMarkClicked;   // the line
        // The first and last line on the screen, 0-based.
        std::pair<std::size_t, std::size_t> linesOnScreen() const;
        newui::Delegate<CppEditor> onScrolled;

        // Ctrl held over a name (or a C++ #include's file name): who knows its language answers with showLink() when it has
        // somewhere to go. In a C++ file findLink() does that.
        newui::Delegate<CppEditor, std::size_t> onLinkAsked;
        // The name at `offset` underlined, with the hand cursor, if Ctrl is still held over it and the text is `version`'s.
        void showLink(std::size_t offset, std::uint64_t version);
        void findLink(std::size_t offset);
        // Ctrl+clicked, a link shown there or not: the caret is on the name.
        newui::Delegate<CppEditor> onLinkClicked;

        // Where Go to Definition found a name's definition: 1-based line, column in bytes (libclang's). An empty path:
        // the caret isn't on a name.
        struct DefinitionTarget
        {
            std::wstring path;
            std::size_t line = 0;
            std::size_t column = 0;
        };
        // Go to Definition in a C++ file: reparses, looks up the name at the caret on a worker, then fires
        // onDefinitionFound (unless the text changed meanwhile). False for other kinds of file.
        bool goToDefinition();
        // Its path, flags and libclang session, for a worker's own questions; null for other kinds of file.
        std::shared_ptr<CppDocument> cppDocument() const { return document_; }
        newui::Delegate<CppEditor, const DefinitionTarget&> onDefinitionFound;

        // What the name at a UTF-16 offset is, in a C++ file: looked up on a worker in the parse the squiggles keep
        // (no reparse), then onDescribed, unless the text changed meanwhile or the offset isn't on a name. False for
        // other kinds of file.
        struct Description
        {
            std::size_t offset = 0;
            std::uint64_t version = 0;   // editVersion() when asked: for showHover()
            std::string text;            // UTF-8, as cpptools::Session::describeAt() says it
            std::string usr;             // what the name stands for (cpptools::SymbolAt::usr); may be empty
        };
        bool describeAt(std::size_t offset);
        newui::Delegate<CppEditor, const Description&> onDescribed;

        // libclang's completions at a UTF-16 offset, in a C++ file: on a worker (parsing first if the text has
        // moved on), then onCompleted, even if the text changed meanwhile (the word typed on). False for other kinds
        // of file.
        struct Completions
        {
            std::size_t offset = 0;
            std::uint64_t version = 0;   // editVersion() when asked
            std::vector<CompletionItem> items;
        };
        // In the document's completion unit (CompletionUnits), or in the parse the squiggles keep until that is ready.
        bool completeAt(std::size_t offset);
        newui::Delegate<CppEditor, const Completions&> onCompleted;

        // The overloads of the call around a UTF-16 offset, in a C++ file: asked as completions are, then onSignatures,
        // even if the text changed meanwhile. False for other kinds of file, or when the offset isn't in a call.
        struct Signatures
        {
            CallSite call;   // what was asked about
            std::vector<SignatureItem> items;
        };
        bool signaturesAt(std::size_t offset);
        newui::Delegate<CppEditor, const Signatures&> onSignatures;
        // How long typing must pause before the completion unit is parsed again.
        static constexpr std::chrono::milliseconds kCompletionRefreshDelay{ 3000 };

        // The completion list under the caret; any language shows its answers in it.
        CompletionController* completion() const { return completion_; }
    private:
        // Asks the document's completion unit, or its session while the unit is being parsed.
        void askCompletion(CompletionQuestion question, std::size_t offset, std::function<void(CompletionAnswer)> done);
        void scheduleCompletionRefresh();
        newui::RunLoop::TimerHandle completionRefresh_ = newui::RunLoop::kInvalidTimerHandle;

        // Each source of build problems has its own style layer (HighlightController::kBuildLayer + its index here).
        struct BuildMarks
        {
            std::string source;
            std::uint64_t run = 0;
            std::size_t shown = 0;   // how many of the run's problems are in the layer
        };
        std::vector<BuildMarks> buildMarks_;

        // Problems found while typing (problemsWhileTyping()).
        struct FoundProblems
        {
            std::vector<newui::text::TextStyleRange> ranges;   // all of them
            newui::text::PieceTree text;                       // that they are for
        };
        void userTyped();
        void typingPaused();
        void caretMoved();
        // Not typing any more: what waited shows.
        void typingEnded();
        // Holds back what should wait of a layer's new ranges; true when it changed them.
        bool holdProblems(std::size_t layer, std::vector<newui::text::TextStyleRange>& ranges);
        void showHeldProblems();
        TypingPhase typing_ = TypingPhase::Idle;
        std::size_t typedLine_ = 0;
        std::uint64_t caretVersion_ = 0;   // editVersion() when the caret was last seen
        newui::RunLoop::TimerHandle typingTimer_ = newui::RunLoop::kInvalidTimerHandle;
        std::map<std::size_t, FoundProblems> heldProblems_;   // by layer: the ones with something held back

        // A problem's message while the pointer is on its squiggle or on the text after its line.
        newui::SyncReturn handleMouseMove(newui::View& sender, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseLeft(newui::View& sender, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseDown(newui::View& sender, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleMouseUp(newui::View& sender, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::SyncReturn handleKeyUp(newui::View& sender, std::uint32_t keyMask, int character, int repeats, std::uint32_t key);
        newui::SyncReturn handleScrolled(newui::View& sender, const newui::Point& offset);
        // Asks about the name at the point (the text control's), if it isn't the one asked about.
        void followLink(const newui::Point& point);
        void clearLink();
        LinkText link_;              // asked about; length 0: none
        bool linkShown_ = false;
        newui::CursorKind cursorBeforeLink_ = newui::CursorKind::IBeam;
        std::optional<LinkText> linkPressed_;   // the button went down on it, with Ctrl
        newui::Connection mouseUpConnection_;
        newui::Connection keyUpConnection_;
        newui::Connection scrolledConnection_;
        // Hides the tooltip and drops a hover not answered yet: a key, a click, an edit.
        void hideHover();
        // Whether the pointer is on this editor's window (not another tab's, a dialog or another app).
        bool pointerIsOver() const;
        // Shows the tooltip under the pointer, and hides it once the pointer leaves the window.
        void showTooltip(const newui::Point& screen, const std::string& text);
        static constexpr std::chrono::milliseconds kTooltipWatch{ 100 };
        newui::RunLoop::TimerHandle tooltipWatch_ = newui::RunLoop::kInvalidTimerHandle;
        static constexpr float kTooltipOffset = 18.0f;   // below the pointer
        HoverTooltip* problemTooltip_ = nullptr;   // the text control's. Problems first; showHover() answers when there are none
        void restartHoverTimer(std::size_t offset, const newui::Point& screen);
        void stopHoverTimer();
        newui::RunLoop::TimerHandle hoverTimer_ = newui::RunLoop::kInvalidTimerHandle;
        std::size_t hoverOffset_ = newui::TextController::npos;   // the character the pointer is on, while no problem shows
        newui::Point hoverScreen_;
        newui::Connection mouseMoveConnection_;
        newui::Connection mouseLeftConnection_;
        newui::Connection mouseDownConnection_;
        std::shared_ptr<CppDocument> document_;   // what the parse thinks the text is (its path), shared with the worker

        // Points the highlight passes at what kind of file is loaded (see FileKind).
        void applyFileKind(FileKind kind);
        FileKind fileKind_ = FileKind::Cpp;

        static constexpr std::size_t kMegabyte = 1024 * 1024;   // in characters
        Analysis analysisFor(std::size_t length) const;
        // Changes analysis_ and what is shown to match, and runs the passes there are on the text.
        void setAnalysis(Analysis analysis);
        void refreshNotice();
        std::string largeFileMessage() const;   // empty: nothing is off
        Analysis analysis_ = Analysis::Full;
        bool analyzeAnyway_ = false;
        std::string languageNotice_;
        std::string languageNoticeAction_;

        // Word wrap and the highlight pauses, from the options (Settings); re-applied when one changes.
        void applySettings();
        newui::SyncReturn handleSettingChanged(Settings& settings, std::string key);
        newui::Connection settingsConnection_;

        // The language's font and colors (EditorAppearance) in the current theme. A change of several appearance
        // settings at once is applied once, after them.
        void applyAppearance();
        bool appearancePending_ = false;

        // The host's theme changed: take the colors that were set when this editor was built again.
        newui::SyncReturn handleThemeChanged(ThemeEvents& events);
        newui::Connection themeConnection_;

        // host as passed to setupUI() (root itself, or a caller-supplied contentHost - see
        // setupUI()'s own comment) - kept so load() can size/position loadingProgress_ against it;
        // nothing else here previously needed to remember it.
        newui::View* host_ = nullptr;

        // A thin, indeterminate progress bar across the top of the editor, shown for however long
        // the first background parse of a freshly loaded file takes (see load()'s own comment on
        // why that can't run synchronously) and hidden once it lands - there's no way to know real
        // percent-complete from an opaque libclang parse, so this just animates to say "working",
        // the same "at least show it's not locked up" ask this exists for in the first place.
        newui::Progress* loadingProgress_ = nullptr;
        newui::RunLoop::TimerHandle loadingProgressTimer_ = newui::RunLoop::kInvalidTimerHandle;
        float loadingProgressPhase_ = 0.0f;   // radians; drives a smooth 0<->1 back-and-forth sweep
        void startLoadingAnimation();
        void stopLoadingAnimation();
        // Find / Replace / Go to line overlays over the editor. Declared after highlight_ (which it feeds
        // matches to) so it is destroyed first.
        std::unique_ptr<FindReplaceController> find_;
        // The row under the panes: the caret's position and `< 1 of N problems >`. Declared after find_
        // (its arrows and ticks go through it) so it is destroyed first.
        std::unique_ptr<EditorStatusBar> status_;

        // Ctrl+F / Ctrl+H / Ctrl+G, for a host that doesn't route those commands to execCommand() itself
        // (VS does, through the managed Exec; a plain newui window such as testharness does not). Subscribed
        // to the root's onKeyDown, which fires for every key before the focused control sees it - the same
        // way the designer's own hot keys are hooked.
        newui::SyncReturn handleKeyDown(newui::View& sender, std::uint32_t keyMask, int keyCharVal,
            int repeatCount, std::uint32_t VKeyCode);
        newui::Connection keyConnection_;

        // Re-resolves the symbol-occurrence highlight (semantic, via cpptools) for wherever the
        // caret now is, every time it moves. Subscribed to textControl_'s own caret, not any
        // higher-level "the document changed" event - this needs to react to a plain caret move
        // with no edit at all (e.g. arrow keys, clicking around).
        newui::SyncReturn handleCaretMoved(newui::text::Caret& sender);
        newui::Connection caretConnection_;

        // Ctrl+/ and Enter (EditorTyping.h) in a file with a lexer; a typed } outdents.
        newui::SyncReturn handleTypingKey(newui::TextControl& sender, std::uint32_t keyMask, std::uint32_t key);
        newui::SyncReturn handleCharTyped(newui::TextControl& sender, char16_t ch);
        void applyTyping(const TypingEdit& edit);
        newui::Connection typingKeyConnection_;
        newui::Connection charTypedConnection_;

        // The bob breadcrumb (breadcrumb()): the outline, rebuilt when the colors pass lands, and the path at the caret.
        static constexpr float kBreadcrumbHeight = 22.0f;
        newui::Label* breadcrumb_ = nullptr;
        std::vector<lex::bob::OutlineItem> outline_;
        std::vector<lex::bob::OutlineItem> serverOutline_;
        std::uint64_t serverOutlineVersion_ = 0;   // 0: none
        bool outlineFromServer_ = false;
        void refreshOutline();
        void refreshBreadcrumb();
        void showOutlineMenu();
        newui::SyncReturn handleBreadcrumbClicked(newui::View& sender, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys);
        newui::Connection breadcrumbConnection_;
        EditorNotice* notice_ = nullptr;
        newui::Connection noticeConnection_;
    };
}
