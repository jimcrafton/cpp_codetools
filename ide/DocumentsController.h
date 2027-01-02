#pragma once

#include "IdeContext.h"

#include <DocumentTabs.h>

#include <profile/profile.h>

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace newui
{
    class Button;
    class Label;
    class SubView;
}

namespace classmodel
{
    struct DiagramView;
}
namespace CodeToolsVsix
{
    class ClassViewModel;
    class ClassEdits;
    struct MemberEditRequest;
    class CppEditor;
}

namespace codetools
{
    // The open documents: one tab each, in the window's documentArea. Picks the editor for a file from its extension.
    class DocumentsController : public newui::Controller
    {
    public:
        explicit DocumentsController(newui::SubView& area);

        // Adds the file commands (file.openFile, file.save, file.closeTab).
        void bind(IdeContext& context);

        CodeToolsVsix::DocumentTabs& tabs() { return *tabs_; }
        // Class edits (CL-3a): their buffers are these tabs (a closed file opens behind the one shown).
        CodeToolsVsix::ClassEdits& classEdits() { return *classEdits_; }
        // Undo Last Class Edit (Edit menu, Ctrl+Z in a diagram or the Symbols view): the status bar says what happened.
        bool undoClassEdit();
        // A member edit from a diagram or the Symbols view (CL-3b), planned by the class's language back end. The status
        // bar says why when it can't be made.
        bool requestMemberEdit(const CodeToolsVsix::MemberEditRequest& request);

        static ::DocumentType typeFor(const std::wstring& path);
        // Where class diagram tabs read their classes (the explorer's); set once, before any diagram opens.
        void setClassView(CodeToolsVsix::ClassViewModel* classView);
        // A new tab, or the one already showing the file; null (and a message) when it cannot be opened.
        CodeToolsVsix::NativeEditor* open(const std::wstring& path);
        // A new class diagram that isn't on disk yet, named `path` (marked modified), from .ctdiagram text. Its first save
        // writes it: at `path`, or where the user picks (Save As) when `askName`. Closed untouched, it leaves nothing.
        CodeToolsVsix::NativeEditor* openNewDiagram(const std::wstring& path, const std::string& text, bool askName);
        // A new text document that isn't on disk yet, named `path` (marked modified); its first save writes it there.
        // The tab already showing `path`, when there is one, instead.
        CodeToolsVsix::NativeEditor* openNewText(const std::wstring& path, const std::wstring& text);
        // open(), with the caret at line:column (1-based).
        CodeToolsVsix::NativeEditor* openAt(const std::wstring& path, std::size_t line, std::size_t column);
        // As a tab behind the one that is looked at, which keeps the focus.
        CodeToolsVsix::NativeEditor* openInBackground(const std::wstring& path);
        // Tints lines (a jump target) in an open C++ editor; "line:column:endLine:endColumn" when both columns are known.
        static void highlight(CodeToolsVsix::NativeEditor& editor, std::size_t line, std::size_t endLine, std::size_t column = 0, std::size_t endColumn = 0);
        bool saveActive();
        // Saves the tab open on this file, if it has unsaved edits; false when it could not be written.
        bool saveFile(const std::wstring& path);
        // Saves every tab and hidden buffer with unsaved edits; false when any could not be saved.
        bool saveAll();
        // Closes the selected tab, asking first (save, don't save, cancel) when it has unsaved edits. False when it stays.
        bool closeActive();
        // Undo in the selected tab; in a class diagram, the last class edit.
        bool canUndoActive() const;
        void undoActive();
        // Opens the selected editor's find box and gives it the keyboard.
        void findInActive();
        // Asks the same about every tab with unsaved edits, before the window closes; closes nothing. False to stay open.
        bool mayCloseAll();
        // How many tabs have unsaved edits.
        std::size_t unsavedCount() const;
        // Closes every tab without asking; the editors' windows are children of the frame's, so this runs while those still exist.
        void closeAll();

        // Hidden buffers (CL-3c): a class edit's files past the first few that weren't open, and the strip above the editors
        // that says so. Save all writes them (and the open tabs those edits changed); false when one couldn't be written.
        bool saveHiddenBuffers();
        // The strip's Review: the files with their diffs; one picked opens as a tab, its buffer kept.
        void reviewHiddenBuffers();
        // Asks once about every hidden buffer, naming the edits (save, discard, cancel); saved or discarded, they close.
        // False on cancel. Before the window or the folder closes.
        bool settleHiddenBuffers();
        // What the strip says ("" when it is hidden).
        std::string stripText() const;

        // A right press in a C++ editor's text (posted, after the press): shows the editor's context menu.
        std::function<void(CodeToolsVsix::CppEditor& editor)> onEditorContextMenu;
        // The Designer's "Ask Claude" on a selection: the .newui's path and the selection as .newui text.
        newui::Delegate<DocumentsController, const std::wstring&, const std::string&> onDesignerAskClaude;
        // Query: (documentPath, className, header) - the header the open folder defines className in, for the .newui at
        // documentPath (a Designer finding its controller's); left empty when unknown or ambiguous.
        newui::Delegate<DocumentsController, const std::string&, const std::string&, std::string&> onFindClassHeader;
        // A diagram's zoom and scroll, which the private workspace state keeps by the diagram's path. Query: (path, view,
        // found) when a diagram is loaded; notice: (path, view) whenever they change.
        newui::Delegate<DocumentsController, const std::wstring&, classmodel::DiagramView&, bool&> onDiagramViewWanted;
        newui::Delegate<DocumentsController, const std::wstring&, const classmodel::DiagramView&> onDiagramViewChanged;
        // A document is about to be written to `path`: a listener may change its text, and says in `note` what the user should know.
        newui::Delegate<DocumentsController, CodeToolsVsix::NativeEditor&, const std::wstring&, std::string&> onBeforeSave;
        // A document was written to disk (UTF-8 path).
        newui::Delegate<DocumentsController, const std::string&> onSaved;
        // From a Profile tab (its path): go to a line of a source file, as that was compiled.
        newui::Delegate<DocumentsController, const std::wstring&, const profile::Profile::SourceFile&, std::size_t> onOpenProfiled;
        // An editor was made for a tab; the tab has it by the next turn of the run loop.
        newui::Delegate<DocumentsController> onEditorCreated;
        // The C++ file in the selected tab changed.
        newui::Delegate<DocumentsController, const std::wstring&> onActiveSourceChanged;
        // The caret moved in the selected tab's C++ editor: its path and the 1-based line (what the explorer follows).
        newui::Delegate<DocumentsController, const std::wstring&, std::size_t> onActiveCaretLine;

    protected:
        void beforeDestruction() override;

    private:
        // Writes the editor's text to `path`, after onBeforeSave.
        bool write(CodeToolsVsix::NativeEditor& editor, const std::wstring& path, std::string& note);
        static constexpr std::size_t kMaxFilesNamed = 10;   // in one question
        static constexpr const char* kEditSource = "class edits";   // the editors' mark source for edit diagnostics

        // The class edits' latest diagnostics in the open editors.
        void showEditDiagnostics();
        void refreshStrip();
        void closeCleanHidden();   // a hidden buffer whose text is the file's again (saved, reloaded, undone by hand)
        newui::SubView* strip_ = nullptr;   // in the area's tree (codetools.newui)
        newui::Label* stripText_ = nullptr;
        newui::Button* stripUndo_ = nullptr;
        CodeToolsVsix::ClassEdits* classEdits_ = nullptr;   // owned (createOwned)
        std::uint64_t markedRun_ = 0;
        std::set<std::wstring> markedFiles_;   // lower case: the editors that show some

        // The question about tabs `dirty`; saves them on "yes". False on cancel or when one could not be saved.
        bool saveOrDiscard(const std::vector<CodeToolsVsix::NativeEditor*>& dirty);
        std::vector<CodeToolsVsix::NativeEditor*> unsaved() const;
        bool save(std::size_t index);   // false, and a message, when it could not be written
        // Where tab `index` is saved: its path, or a Save As answer for a new document without a name yet ("" when
        // cancelled).
        std::wstring savePathFor(std::size_t index) const;
        std::vector<std::wstring> unnamed_;   // new documents whose first save asks for a name
        std::size_t indexOf(const CodeToolsVsix::NativeEditor* editor) const;   // tabs().count() when it is gone

        IdeContext* context_ = nullptr;
        bool asking_ = false;   // the question is up: a second close waits for its answer
        CodeToolsVsix::DocumentTabs* tabs_ = nullptr;   // owned by the area's view tree
        CodeToolsVsix::ClassViewModel* classView_ = nullptr;   // the explorer's; dropped when it goes
        // A diagram's declaration: opened (activate), or the caret moved in a tab already open on it.
        void showDeclaration(const std::string& path, std::size_t line, bool activate);
    };
}
