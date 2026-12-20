#pragma once

// Class edits (docs/class-view-plan.md §5.1, CL-3a): one edit the diagram or the Symbols view makes, spanning several
// files, applied to the open buffers (a file that isn't open gets a background tab; nothing is saved), and undone as
// one step. Checks run after it in the background and publish what they find as edit diagnostics.

#include "DocumentEditService.h"

#include <newui/delegate.h>
#include <newui/models.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace newui { class RunLoop; }

namespace CodeToolsVsix
{
    class NativeEditor;

    // One replacement in a file, in UTF-8 bytes into the text it was planned on (the planners' unit).
    struct ByteEdit
    {
        std::size_t offset = 0;
        std::size_t length = 0;   // 0: an insert
        std::string text;
    };

    struct ClassEditFile
    {
        std::wstring path;
        std::vector<ByteEdit> edits;   // into the file's text as the buffer has it now; not overlapping
    };

    struct ClassEdit
    {
        std::string label;                   // what it did ("Make shapeAt private"); Undo says it
        std::vector<ClassEditFile> files;
        std::vector<std::string> subjects;   // the classes and members it is about (ids): their rows get its diagnostics
        std::vector<std::string> checks;     // names of the checks to run once it is applied
    };

    // A file's text before and after an edit.
    struct FileChange
    {
        std::wstring path;
        std::wstring before;
        std::wstring after;
    };

    // The "changed since" check (shared with the Claude panel's Undo this turn): whether an editor's text is still what
    // an edit left. And the restore: the editor's text back to `before` as one undoable edit, replacing only what
    // differs, so the rest of the text (and what is marked in it) stays put.
    bool unchangedSince(const NativeEditor& editor, const FileChange& change);
    bool restoreBefore(NativeEditor& editor, const FileChange& change);

    // What a check found.
    struct EditDiagnostic
    {
        std::wstring path;
        std::size_t line = 0;     // 1-based
        std::size_t column = 0;   // 1-based; 0: the line
        bool isError = true;
        std::string message;
        std::string symbolId;     // the member or class it is about ("" none)
    };

    // What a check reads, on a worker thread: the edit, and each edited file's text after it (UTF-8).
    struct EditCheckInput
    {
        std::string label;
        std::vector<std::string> subjects;
        std::vector<std::pair<std::wstring, std::string>> files;
    };
    using EditCheck = std::function<std::vector<EditDiagnostic>(const EditCheckInput&)>;

    // The class edits made in one window: the undo history and the latest checks' diagnostics.
    class ClassEdits : public newui::Model
    {
    public:
        static constexpr std::size_t kMaxUndo = 50;
        // The check that tests use: every line holding kTestMarker is an error about the edit's first subject.
        static constexpr const char* kTestCheck = "test-marker";
        static constexpr const char* kTestMarker = "CLASS_EDIT_TEST_ERROR";
        static std::vector<EditDiagnostic> testMarkerCheck(const EditCheckInput& input);

        ClassEdits() = default;

        // Where the buffers are: a query for the editor showing a file (path, opened, editor), answered by whoever owns
        // the tabs; it opens a background tab when the file isn't open (and says so in `opened`). Null: it can't.
        newui::Delegate<ClassEdits, const std::wstring&, bool&, NativeEditor*&> onEditorWanted;
        // An undo put back a file whose tab the edit had opened, and its text is the file's again: the tab can close.
        newui::Delegate<ClassEdits, const std::wstring&> onTabDone;

        // Checks post their results to `loop`; without one they run before apply() returns.
        void setRunLoop(newui::RunLoop* loop) { loop_ = loop; }

        // Applies the edit to the open buffers, opening a background tab for a file that isn't open. Every file is checked
        // before any changes: false, `error` says why, and nothing changed when one can't be applied.
        bool apply(const ClassEdit& edit, std::string& error);

        bool canUndo() const { return !history_.empty(); }
        std::string undoLabel() const { return history_.empty() ? std::string() : history_.back().label; }
        // Undoes the last class edit in every file it touched (a tab it opened, and nobody saved since, closes again).
        // A file edited since refuses the whole undo: false, nothing changes, and `error` names the files.
        bool undo(std::string& error);

        // Checks by name (registered once, plain functions; they run on a worker).
        void addCheck(const std::string& name, EditCheck check);
        const std::vector<EditDiagnostic>& diagnostics() const { return diagnostics_; }
        std::uint64_t diagnosticsRun() const { return run_; }   // changes whenever diagnostics() does

        // Each applied edit, and each undo, file by file: for the MCP edit observer.
        newui::Delegate<ClassEdits, const std::vector<FileChange>&> onApplied;

    protected:
        void beforeDestruction() override;

    private:
        struct Entry
        {
            std::string label;
            std::vector<FileChange> changes;
            std::vector<std::wstring> opened;   // the files it opened a tab for
            std::uint64_t run = 0;              // its checks' run
        };

        NativeEditor* editorFor(const std::wstring& path, bool& opened);
        void startChecks(const ClassEdit& edit, const std::vector<FileChange>& changes);
        void deliver(std::uint64_t run, std::vector<EditDiagnostic> found);
        void joinChecks();

        newui::RunLoop* loop_ = nullptr;
        std::vector<Entry> history_;
        std::map<std::string, EditCheck> checks_;
        std::vector<EditDiagnostic> diagnostics_;
        std::uint64_t run_ = 0;
        std::thread worker_;
        std::atomic<std::uint64_t> wanted_{ 0 };   // the run whose results are still wanted
    };
}
