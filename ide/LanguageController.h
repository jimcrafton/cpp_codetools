#pragma once

#include "IdeContext.h"

#include <CppEditor.h>
#include <SymbolQueries.h>

#include <newui/piecetree.h>
#include <newui/controllers.h>
#include <newui/delegate.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    // What a language's tooling does for the editor tabs it handles (bob through BobService, C++ through each editor's
    // libclang parse). The base follows the tabs: it hooks each editor of the language (resting the pointer asks the
    // subclass for a hover), tells the subclass when the open files or their texts change, and opens what Go to
    // Definition finds. LanguageCommandsController routes the Edit commands to the language of the selected tab.
    class LanguageController : public newui::Controller
    {
    public:
        static constexpr std::chrono::milliseconds kPoll{ 200 };

        struct OpenDocument
        {
            std::string path;   // UTF-8, as the tab names it
            CodeToolsVsix::CppEditor* editor = nullptr;
        };

        void bind(IdeContext& context);
        // Starts following the tabs (needs the run loop).
        void start();
        // Before the window closes: stops following the tabs, then stopLanguage().
        void shutdown();

        // Whether this language handles the editor's file.
        virtual bool handles(const CodeToolsVsix::CppEditor& editor) const = 0;
        // Go to Definition at the editor's caret; the answer comes later, through definitionFound(). False when it
        // can't be asked (the reason already said).
        virtual bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) = 0;
        // Whether a file, open or not, is this language's.
        virtual bool handlesFile(const std::string& path) const = 0;
        // Every use of the symbol at the place; whether it can be renamed, and with what to start; and the rename worked out,
        // not applied. The work is off the UI thread, the answer on it; none comes once the language is stopped.
        using ReferencesHandler = std::function<void(const CodeToolsVsix::SymbolReferences&)>;
        using RenameStartHandler = std::function<void(const CodeToolsVsix::RenameStart&)>;
        using RenameHandler = std::function<void(const CodeToolsVsix::SymbolRename&)>;
        virtual void references(const CodeToolsVsix::SymbolPlace& place, ReferencesHandler handler) = 0;
        virtual void prepareRename(const CodeToolsVsix::SymbolPlace& place, RenameStartHandler handler) = 0;
        virtual void rename(const CodeToolsVsix::SymbolPlace& place, const std::string& newName, RenameHandler handler) = 0;
        // What a file declares (Go to Symbol in File), and what every file of the folder does; answered as above, the
        // second perhaps in parts (SymbolList::done). None of them for a language that can't say.
        using SymbolsHandler = std::function<void(const CodeToolsVsix::SymbolList&)>;
        virtual void outline(const CodeToolsVsix::SymbolPlace& place, SymbolsHandler handler) = 0;
        virtual void workspaceSymbols(SymbolsHandler handler) = 0;
        // The UTF-16 offset of a 1-based line and column in code points (what the language servers say); npos when the
        // text is shorter. lineColumnOf() the other way.
        static std::size_t offsetOf(const std::wstring& text, std::size_t line, std::size_t column);
        // What asked for completion: Edit > Complete, a character the language triggers on (after a receiver: only its
        // selectors are wanted), or the first letter of a word typed outside a comment or string. Only Invoked says
        // when there is nothing.
        enum class CompletionTrigger
        {
            Invoked,
            Character,
            Word
        };
        // Completion at the editor's caret, in the editor's completion list (CompletionController: the keys, narrowing
        // and inserting are the same for every language). False when it can't be asked.
        bool complete(CodeToolsVsix::CppEditor& editor, const std::string& path, CompletionTrigger trigger = CompletionTrigger::Invoked);

    protected:
        void beforeDestruction() override;

        // A completion request, for complete(): what was asked, handed back to completionsFound().
        struct CompletionAsk
        {
            std::string path;
            std::size_t caret = 0;          // UTF-16 offset
            std::size_t start = 0;          // where the word being completed starts
            std::uint64_t editVersion = 0;  // the editor's, when asked
            std::wstring typed;             // the word from start to caret, when asked
            CompletionTrigger trigger = CompletionTrigger::Invoked;
            bool automatic() const { return trigger != CompletionTrigger::Invoked; }
        };
        // Asks the language what fits at ask.caret; it answers later with completionsFound(). False when it can't
        // (the reason already said unless ask.automatic()).
        virtual bool requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask)
        {
            (void)editor;
            if (!ask.automatic())
            {
                say("No completion for this language yet");
            }
            return false;
        }
        // Whether typing `typed` (now just before `caret` in `text`) asks for completion on its own: C++ after . -> ::,
        // bob after the space that follows a receiver.
        virtual bool triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const
        {
            (void)text;
            (void)caret;
            (void)typed;
            return false;
        }
        // What starts a line comment ("//", "#"): a word typed after it on its line opens no list, even before the
        // editor has colored the comment.
        virtual std::wstring lineCommentStart() const { return std::wstring(); }
        // The language's answer: shown in the editor's list, unless the tab is gone or its text changed since (other than
        // the same word typed on, which the list narrows to).
        void completionsFound(const CompletionAsk& ask, std::vector<CodeToolsVsix::CompletionItem> items);

        // The open tabs of this language changed: one opened or closed, or a text changed. Called from the poll, and
        // from sync().
        virtual void documentsChanged(const std::vector<OpenDocument>& documents) { (void)documents; }
        // Mixed into the poll's comparison, so a change to it calls documentsChanged() too (bob: BobService's documents).
        virtual std::size_t pollKey() const { return 0; }
        // The pointer rested on a character: answer with showHover() on the editor, or not at all.
        virtual void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) = 0;
        // Ctrl is held over the name at an offset: answer with showLink() on the editor when it has a definition.
        virtual void linkAsked(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) = 0;
        // A new editor of this language: subscribe to more of its events (kept, and dropped with the editor).
        virtual void connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections)
        {
            (void)editor;
            (void)connections;
        }
        // Ends whatever the language runs (shutdown, destruction).
        virtual void stopLanguage() {}

        // documentsChanged() now, if anything changed since the last call; keeps the hover hooks up to date too.
        void sync();
        std::vector<OpenDocument> openDocuments() const;
        // The open tab of `path` if this language handles it.
        CodeToolsVsix::CppEditor* editorFor(const std::string& path) const;
        // The path of the editor's tab ("" when it has none).
        std::string pathOf(const CodeToolsVsix::CppEditor& editor) const;
        // Opens the target, or says nothing was found.
        void definitionFound(const CodeToolsVsix::CppEditor::DefinitionTarget& target);
        // The Output pane and the status bar.
        void say(const std::string& message);
        // 1-based line, and column in code points, of a UTF-16 offset.
        static void lineColumnOf(const newui::text::PieceTree& text, std::size_t offset, std::size_t& line, std::size_t& column);

        IdeContext* context_ = nullptr;
        newui::RunLoop* loop_ = nullptr;

    private:
        struct Hooks
        {
            std::string path;
            std::vector<newui::ScopedConnection> connections;   // [0] onPointerRest; cleared if the editor goes first
        };
        void poll();
        void hookEditors(const std::vector<OpenDocument>& documents);
        // After a character is typed: what, if anything, it asks for.
        void charTyped(const std::string& path, newui::TextControl& text, wchar_t typed);

        std::size_t pollHash_ = 0;   // the language's tabs, their texts' versions and pollKey()
        bool synced_ = false;
        newui::ScopedConnection opened_;
        std::map<CodeToolsVsix::CppEditor*, Hooks> hooks_;
        std::map<CodeToolsVsix::CppEditor*, std::size_t> wordAsked_;   // where the last word asked about by typing starts
    };
}
