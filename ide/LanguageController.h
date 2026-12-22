#pragma once

#include "IdeContext.h"

#include <CppEditor.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace newui
{
    class RunLoop;
}

namespace codetools
{
    // What a language's tooling does for the editor tabs it handles (bob through bobc --serve, C++ through each editor's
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

    protected:
        void beforeDestruction() override;

        // The open tabs of this language changed: one opened or closed, or a text changed. Called from the poll, and
        // from sync().
        virtual void documentsChanged(const std::vector<OpenDocument>& documents) { (void)documents; }
        // Mixed into the poll's comparison, so a change to it calls documentsChanged() too (bob: the build session).
        virtual std::size_t pollKey() const { return 0; }
        // True to call documentsChanged() on the next poll even with nothing changed (bob: no server yet).
        virtual bool wantsSync() const { return false; }
        // The pointer rested on a character: answer with showHover() on the editor, or not at all.
        virtual void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) = 0;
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
        // Opens the target, or says nothing was found.
        void definitionFound(const CodeToolsVsix::CppEditor::DefinitionTarget& target);
        // The Output pane and the status bar.
        void say(const std::string& message);
        // 1-based line, and column in code points, of a UTF-16 offset.
        static void lineColumnOf(const std::wstring& text, std::size_t offset, std::size_t& line, std::size_t& column);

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

        std::size_t pollHash_ = 0;   // the language's tabs, their texts' versions and pollKey()
        bool synced_ = false;
        std::map<CodeToolsVsix::CppEditor*, Hooks> hooks_;
    };
}
