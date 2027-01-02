#pragma once

#include "LanguageController.h"

#include <CppSymbolQueries.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace codetools
{
    class BuildController;
    class ExplorerController;

    // C++ hover, Go to Definition, completion and signature help, from each editor's own libclang parses (CppEditor::describeAt,
    // goToDefinition, completeAt, signaturesAt); Find References and Rename from the project index too, on a worker of its own
    // (CppSymbolQueries).
    class CppLanguageController : public LanguageController
    {
    public:
        static constexpr std::size_t kMaxUnindexedFiles = 2000;   // looked through for a rename's old name

        void bind(IdeContext& context, ExplorerController& explorer, BuildController& build);

        bool handlesFile(const std::string& path) const override;
        void references(const CodeToolsVsix::SymbolPlace& place, ReferencesHandler handler) override;
        void prepareRename(const CodeToolsVsix::SymbolPlace& place, RenameStartHandler handler) override;
        void rename(const CodeToolsVsix::SymbolPlace& place, const std::string& newName, RenameHandler handler) override;
        void outline(const CodeToolsVsix::SymbolPlace& place, SymbolsHandler handler) override;
        void workspaceSymbols(SymbolsHandler handler) override;

        // Query (USR, more): more to say about a declaration, under what the compiler says when the pointer rests on its name.
        newui::Delegate<CppLanguageController, const std::string&, std::string&> onDescribing;

        bool handles(const CodeToolsVsix::CppEditor& editor) const override;
        bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) override;

    protected:
        bool requestCompletions(CodeToolsVsix::CppEditor& editor, const CompletionAsk& ask) override;
        // After . -> and :: (libclang lists the members, or the scope's names).
        bool triggersCompletion(const newui::text::PieceTree& text, std::size_t caret, wchar_t typed) const override;
        std::wstring lineCommentStart() const override { return L"//"; }
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void linkAsked(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections) override;

        void documentsChanged(const std::vector<OpenDocument>& documents) override;
        std::size_t pollKey() const override;   // the libclang quarantine's
        void stopLanguage() override;

    private:
        // Runs on the worker; what it returns runs on the UI thread, unless the language stopped.
        using SymbolJob = std::function<std::function<void()>(CodeToolsVsix::CppSymbolQueries&)>;
        void ask(const CodeToolsVsix::SymbolPlace& place, SymbolJob job);
        void work();

        // The editor's libclang problems, with their fixes, to the Problems list.
        void showProblems(const std::string& path, const CodeToolsVsix::CppEditor& editor);
        static constexpr const char* kProblemSource = "clang";
        std::set<std::string> listed_;   // files with some there

        // The files libclang crashed on (cpptools::Quarantine): a line and "Try again" on their tabs, a row in Problems.
        void showStopped(const std::vector<OpenDocument>& documents);
        void tryAgain(const std::string& path);
        static constexpr const char* kStoppedSource = "clang stopped";
        static constexpr const char* kStoppedNote = "C++ analysis stopped for this file: libclang crashed";
        std::map<std::string, std::string> stopped_;   // the ones with a row there: lower-case key -> path
        std::set<std::string> noticed_;                // the tabs with the line

        BuildController* build_ = nullptr;
        ExplorerController* explorer_ = nullptr;
        std::thread worker_;   // started by the first question
        std::mutex mutex_;     // guards jobs_ and stopping_
        std::condition_variable wake_;
        std::deque<std::function<void()>> jobs_;
        bool stopping_ = false;
        std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);

        // Signature help for the call at the editor's caret, if it is in one.
        void requestSignatures(const std::string& path);
        // The caret moved while signature help is open: closes it outside its call, asks again in another argument.
        void signatureCaretMoved(const std::string& path);

        // The last completion asked of each editor (an editor's answer matches it by caret and text version).
        std::map<CodeToolsVsix::CppEditor*, CompletionAsk> asked_;
    };
}
